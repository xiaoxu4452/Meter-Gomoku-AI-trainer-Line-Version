#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Unit and end-to-end tests for Momoku's cross-platform distributed cluster."""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from urllib import error as urlerror
from urllib import request as urlrequest

REPO_ROOT = Path(__file__).resolve().parent.parent
SCRIPTS_DIR = REPO_ROOT / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import momoku_cluster as mc  # noqa: E402
import momoku_tune as mt  # noqa: E402

COMMIT_A = "a" * 40
COMMIT_B = "b" * 40
COMMIT_C = "c" * 40
SHA_A = "1" * 64
SHA_B = "2" * 64
SHA_C = "3" * 64


def write_tiny_openings(path: Path, count: int = 8) -> Path:
    coords = [(x, y) for x in range(1, 14) for y in range(1, 14) if (x, y) != (7, 7)]
    openings = [
        {"id": f"op_{i:03d}", "moves": ["7,7", f"{coords[i % len(coords)][0]},{coords[i % len(coords)][1]}"]}
        for i in range(count)
    ]
    path.write_text(json.dumps({"openings": openings}), encoding="utf-8")
    return path


def make_git_result(
    task_idx: int,
    lease_epoch: int,
    *,
    pair_bin: int = 4,
    wins: int = 2,
    draws: int = 0,
    losses: int = 0,
    base_commit: str = COMMIT_A,
    cand_commit: str = COMMIT_B,
    base_sha256: str = SHA_A,
    cand_sha256: str = SHA_B,
    base_nnue_mode: str = "classical",
    base_nnue_sha256: str | None = None,
    cand_nnue_mode: str = "classical",
    cand_nnue_sha256: str | None = None,
    matchup_id: int = 0,
) -> dict[str, object]:
    return {
        "task_idx": task_idx,
        "lease_epoch": lease_epoch,
        "matchup_id": matchup_id,
        "pair_bin": pair_bin,
        "wins": wins,
        "draws": draws,
        "losses": losses,
        "base_source": f"git:{base_commit}",
        "cand_source": f"git:{cand_commit}",
        "base_sha256": base_sha256,
        "cand_sha256": cand_sha256,
        "base_nnue_mode": base_nnue_mode,
        "base_nnue_sha256": base_nnue_sha256,
        "cand_nnue_mode": cand_nnue_mode,
        "cand_nnue_sha256": cand_nnue_sha256,
    }


def git_run(repo: Path, *args: str) -> str:
    return subprocess.check_output(
        ["git", "-C", str(repo), *args],
        text=True,
        stderr=subprocess.PIPE,
    ).strip()


class ClusterUnitTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.tmp_path = Path(self.tmp.name)
        self.book = write_tiny_openings(self.tmp_path / "book.json", 128)
        self.store = mc.ClusterStore(self.tmp_path / "cluster.db")

    def tearDown(self) -> None:
        self.store.close()
        self.tmp.cleanup()

    def test_sprt_ordered_prefix_incremental_and_cursor_streaming(self) -> None:
        created = self.store.create_sprt_job(
            {
                "name": "prefix-inc-stream",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(self.book),
                "min_pairs": 120,
                "max_pairs": 120,
                "elo0": 0.0,
                "elo1": 20.0,
                "batch_size": 2,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=2, max_threads=4)
        c2 = self.store.claim_tasks("w2", max_tasks=2, max_threads=4)
        self.assertEqual([t["task_idx"] for t in c1["tasks"]], [0, 1])
        self.assertEqual([t["task_idx"] for t in c2["tasks"]], [2, 3])

        # Submit out-of-order tasks 2 & 3 first: prefix must stay 0!
        self.store.submit_results(
            "w2",
            jid,
            [
                make_git_result(2, c2["tasks"][0]["lease_epoch"]),
                make_git_result(3, c2["tasks"][1]["lease_epoch"]),
            ],
        )
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["done_tasks"], 2)
        self.assertEqual(detail["prefix_pairs"], 0)
        self.assertEqual(detail["sprt"]["pairs"], 0)

        # Count BOTH SPRT calls AND materialized SQLite rows across sequential submissions
        # on a 120-pair job: must be O(1) rows/pair, NOT 120+119+118+... = O(N^2)!
        orig_sprt = mt.compute_pentanomial_sprt
        call_count = 0

        def counting_sprt(*args: object, **kwargs: object) -> object:
            nonlocal call_count
            call_count += 1
            return orig_sprt(*args, **kwargs)  # type: ignore[arg-type]

        orig_factory = self.store.conn.row_factory
        prefix_rows_read = 0

        def counting_factory(cursor: sqlite3.Cursor, row: tuple[object, ...]) -> sqlite3.Row:
            nonlocal prefix_rows_read
            cols = [d[0] for d in cursor.description] if cursor.description else []
            if cols == ["task_idx", "state", "result_json"]:
                prefix_rows_read += 1
            return sqlite3.Row(cursor, row)

        mt.compute_pentanomial_sprt = counting_sprt  # type: ignore[assignment]
        self.store.conn.row_factory = counting_factory  # type: ignore[assignment]
        try:
            # Closing gap 0..1 advances prefix by 4 (pairs 0, 1, 2, 3) + 1 gap row = 5 rows
            self.store.submit_results(
                "w1",
                jid,
                [
                    make_git_result(0, c1["tasks"][0]["lease_epoch"], pair_bin=2, wins=0, draws=2, losses=0),
                    make_git_result(1, c1["tasks"][1]["lease_epoch"], pair_bin=2, wins=0, draws=2, losses=0),
                ],
            )
            # 20 more single-pair sequential submissions: each reads 1 done row + 1 gap row = 2 rows
            for _ in range(20):
                cl = self.store.claim_tasks("w1", max_tasks=1, max_threads=1)
                t = cl["tasks"][0]
                self.store.submit_results(
                    "w1",
                    jid,
                    [make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=2, wins=0, draws=2, losses=0)],
                )
        finally:
            mt.compute_pentanomial_sprt = orig_sprt  # type: ignore[assignment]
            self.store.conn.row_factory = orig_factory

        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["prefix_pairs"], 24)
        self.assertEqual(len(detail["trajectory"]), 24)
        self.assertEqual(call_count, 24)
        # 5 rows for first burst + 20 * 2 rows = 45 rows total (would be >2,000 with fetchall!)
        self.assertEqual(prefix_rows_read, 45)

    def test_max_pairs_cap_still_enforces_min_pairs(self) -> None:
        # 53 double-wins cross STC upper LLR bound, but min_pairs=100 > max_pairs=53
        # -> MUST conclude INCONCLUSIVE, never H1_ACCEPTED!
        created = self.store.create_sprt_job(
            {
                "name": "min-pairs-cap",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 100,
                "max_pairs": 53,
                "batch_size": 30,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        c2 = self.store.claim_tasks("w2", max_tasks=30, max_threads=2)
        self.assertEqual(len(c1["tasks"]) + len(c2["tasks"]), 53)
        self.store.submit_results(
            "w1", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c1["tasks"]]
        )
        resp = self.store.submit_results(
            "w2", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c2["tasks"]]
        )
        self.assertEqual(resp["job_status"], "INCONCLUSIVE")
        self.assertEqual(self.store.get_job_detail(jid)["status"], "INCONCLUSIVE")

    def test_lease_epoch_fencing_and_idempotent_retry(self) -> None:
        created = self.store.create_sprt_job(
            {
                "name": "epoch-fencing",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "lease_ttl_s": 30.0,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c_a = self.store.claim_tasks("worker-A", max_tasks=2, max_threads=2)
        self.assertEqual([t["lease_epoch"] for t in c_a["tasks"]], [1, 1])

        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                (time.time() - 5.0, jid),
            )
        c_b = self.store.claim_tasks("worker-B", max_tasks=2, max_threads=2)
        self.assertEqual([t["task_idx"] for t in c_b["tasks"]], [0, 1])
        self.assertEqual([t["lease_epoch"] for t in c_b["tasks"]], [2, 2])

        # Stale submission from A (epoch 1) MUST be rejected!
        r_stale = self.store.submit_results(
            "worker-A",
            jid,
            [make_git_result(0, 1, pair_bin=0, wins=0, draws=0, losses=2)],
        )
        self.assertEqual(r_stale["accepted"], 0)
        self.assertEqual(r_stale["rejected"], 1)

        # Valid submission from B (epoch 2) succeeds
        r_ok = self.store.submit_results("worker-B", jid, [make_git_result(0, 2)])
        self.assertEqual(r_ok["accepted"], 1)

        # Network retry from B with exact same epoch 2 is idempotent
        r_dup = self.store.submit_results("worker-B", jid, [make_git_result(0, 2)])
        self.assertEqual(r_dup["accepted"], 0)
        self.assertEqual(r_dup["duplicates"], 1)
        self.assertEqual(self.store.get_job_detail(jid)["prefix_pairs"], 1)

    def test_sprt_drains_in_flight_tasks_and_catches_late_fault(self) -> None:
        created = self.store.create_sprt_job(
            {
                "name": "drain-fault",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        c2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.assertEqual(len(c1["tasks"]) + len(c2["tasks"]), 54)

        self.store.submit_results(
            "w1", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c1["tasks"]]
        )
        r_drain = self.store.submit_results(
            "w2", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c2["tasks"][:-1]]
        )
        self.assertEqual(r_drain["job_status"], "draining")
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["status"], "draining")
        self.assertEqual(detail["pending_decision"], "H1_ACCEPTED")

        # No new claims allowed while draining
        self.assertIsNone(self.store.claim_tasks("w3", max_tasks=4, max_threads=4)["job"])

        # Pair 53 reports an engine crash -> MUST invalidate the entire match!
        last_task = c2["tasks"][-1]
        r_fault = self.store.submit_results(
            "w2",
            jid,
            [{"task_idx": last_task["task_idx"], "lease_epoch": last_task["lease_epoch"], "fault": "engine exited rc=-11"}],
        )
        self.assertEqual(r_fault["accepted"], 1)
        self.assertEqual(r_fault["job_status"], "INVALID")
        self.assertIn("engine exited", self.store.get_job_detail(jid)["fault_reason"])

    def test_sprt_draining_expired_lease_invalidates_instead_of_publishing_h1(self) -> None:
        # 53 double-wins trigger draining while pair 53 is still leased by w2.
        # If w2 disconnects and its lease expires, reading dashboard/overview MUST
        # fail closed (INVALID), NEVER publish H1_ACCEPTED!
        created = self.store.create_sprt_job(
            {
                "name": "drain-expire-fail-closed",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        c2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.store.submit_results(
            "w1", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c1["tasks"]]
        )
        r_drain = self.store.submit_results(
            "w2", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c2["tasks"][:-1]]
        )
        self.assertEqual(r_drain["job_status"], "draining")

        # Simulate w2 going offline until lease expires
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                (time.time() - 5.0, jid),
            )
        _ = self.store.get_overview()
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["status"], "INVALID")
        self.assertIn("draining lease expired", detail["fault_reason"])

    def test_sprt_draining_finalizes_cleanly_when_in_flight_succeeds(self) -> None:
        created = self.store.create_sprt_job(
            {
                "name": "drain-clean",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        c2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.store.submit_results(
            "w1", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c1["tasks"]]
        )
        r_drain = self.store.submit_results(
            "w2", jid, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c2["tasks"][:-1]]
        )
        self.assertEqual(r_drain["job_status"], "draining")
        frozen_prefix = self.store.get_job_detail(jid)["prefix_pairs"]

        last_task = c2["tasks"][-1]
        r_done = self.store.submit_results(
            "w2",
            jid,
            [make_git_result(last_task["task_idx"], last_task["lease_epoch"], pair_bin=0, wins=0, draws=0, losses=2)],
        )
        self.assertEqual(r_done["job_status"], "H1_ACCEPTED")
        self.assertEqual(self.store.get_job_detail(jid)["prefix_pairs"], frozen_prefix)

    def test_malformed_result_rejected_atomically_without_partial_commit(self) -> None:
        created = self.store.create_sprt_job(
            {
                "name": "atomic-validation",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        c = self.store.claim_tasks("w1", max_tasks=2, max_threads=2)
        t0, t1 = c["tasks"][0], c["tasks"][1]

        # Batch has one valid item + one malformed item (missing 'draws') -> ENTIRE batch fails!
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w1",
                jid,
                [
                    make_git_result(t0["task_idx"], t0["lease_epoch"]),
                    {"task_idx": t1["task_idx"], "lease_epoch": t1["lease_epoch"], "pair_bin": 2, "wins": 1, "losses": 1},
                ],
            )
        # Wrong pair_bin must also fail
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w1",
                jid,
                [make_git_result(t0["task_idx"], t0["lease_epoch"], pair_bin=3, wins=2, draws=0, losses=0)],
            )
        # Reading overview must not commit partial state; both tasks remain 'leased' and retry succeeds!
        _ = self.store.get_overview()
        self.assertEqual(self.store.get_job_detail(jid)["done_tasks"], 0)
        ok = self.store.submit_results(
            "w1",
            jid,
            [
                make_git_result(t0["task_idx"], t0["lease_epoch"]),
                make_git_result(t1["task_idx"], t1["lease_epoch"], pair_bin=2, wins=0, draws=2, losses=0),
            ],
        )
        self.assertEqual(ok["accepted"], 2)

    def test_version_binding_rejects_unresolved_ref_hijack_and_mismatched_source(self) -> None:
        # 1. Unresolvable git ref MUST be rejected at creation (never stored with commit=None)
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "name": "bad-ref",
                    "base_ref": "nonexistent-branch-xyz-999",
                    "cand_ref": "HEAD",
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                    "no_nnue": True,
                }
            )

        # 2. Real git ref HEAD is pinned to 40-char commit SHA
        created = self.store.create_sprt_job(
            {
                "name": "pin-head",
                "base_ref": "HEAD",
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
            }
        )
        head_sha = created["base_commit"]
        self.assertRegex(head_sha, r"^[0-9a-f]{40}$")
        jid = created["job_id"]
        c = self.store.claim_tasks("w1", max_tasks=2, max_threads=2)
        t0, t1 = c["tasks"][0], c["tasks"][1]

        # 3. Submitting results with wrong cand_source (git:COMMIT_A or local:cand) MUST fail atomically!
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w1",
                jid,
                [
                    make_git_result(t0["task_idx"], t0["lease_epoch"], base_commit=head_sha, cand_commit=COMMIT_B),
                    make_git_result(t1["task_idx"], t1["lease_epoch"], base_commit=head_sha, cand_commit=COMMIT_A),
                ],
            )
        self.assertEqual(self.store.get_job_detail(jid)["done_tasks"], 0)

        with self.assertRaises(ValueError):
            bad_local = make_git_result(t0["task_idx"], t0["lease_epoch"], base_commit=head_sha, cand_commit=COMMIT_B)
            bad_local["cand_source"] = "local:cand"
            self.store.submit_results("w1", jid, [bad_local])
        self.assertEqual(self.store.get_job_detail(jid)["done_tasks"], 0)

        # 4. Conflicting Threads in base_opts or cand_opts (any casing) must be rejected
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "name": "bad-threads",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "threads": 1,
                    "base_opts": {"Threads": 4},
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                    "no_nnue": True,
                }
            )
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "name": "bad-threads-lower",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "threads": 2,
                    "cand_opts": {"threads": 1},
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                    "no_nnue": True,
                }
            )

        # 5. Explicit external engine job binds platform-scoped allowed_sha256 on Coordinator
        ext_job = self.store.create_sprt_job(
            {
                "name": "external-pinned",
                "base_kind": "external",
                "base_ref": "extA",
                "base_allowed_sha256": {"Linux/x86_64": SHA_A},
                "cand_kind": "external",
                "cand_ref": "extB",
                "cand_allowed_sha256": {"Linux/x86_64": SHA_B},
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
            }
        )
        ejid = ext_job["job_id"]
        self.store.upsert_worker_heartbeat({"worker_id": "w-win", "platform": "Windows", "arch": "AMD64"})
        self.store.upsert_worker_heartbeat({"worker_id": "w-lin", "platform": "Linux", "arch": "x86_64"})
        ce = self.store.claim_tasks("w-win", max_tasks=1, max_threads=2)
        et = ce["tasks"][0]
        # Wrong platform (Windows worker submitting Linux-only digest) -> rejected!
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w-win",
                ejid,
                [{
                    "task_idx": et["task_idx"],
                    "lease_epoch": et["lease_epoch"],
                    "pair_bin": 4,
                    "wins": 2,
                    "draws": 0,
                    "losses": 0,
                    "base_source": f"external:base:{SHA_A[:12]}",
                    "cand_source": f"external:cand:{SHA_B[:12]}",
                    "base_sha256": SHA_A,
                    "cand_sha256": SHA_B,
                    "base_nnue_mode": "classical",
                    "base_nnue_sha256": None,
                    "cand_nnue_mode": "classical",
                    "cand_nnue_sha256": None,
                }],
            )
        self.store.release_tasks("w-win", ejid)
        ce2 = self.store.claim_tasks("w-lin", max_tasks=1, max_threads=2)
        et2 = ce2["tasks"][0]
        ok = self.store.submit_results(
            "w-lin",
            ejid,
            [{
                "task_idx": et2["task_idx"],
                "lease_epoch": et2["lease_epoch"],
                "pair_bin": 4,
                "wins": 2,
                "draws": 0,
                "losses": 0,
                "base_source": f"external:base:{SHA_A[:12]}",
                "cand_source": f"external:cand:{SHA_B[:12]}",
                "base_sha256": SHA_A,
                "cand_sha256": SHA_B,
                "base_nnue_mode": "classical",
                "base_nnue_sha256": None,
                "cand_nnue_mode": "classical",
                "cand_nnue_sha256": None,
            }],
        )
        self.assertEqual(ok["accepted"], 1)

    def test_worker_git_fetch_missing_pinned_commit_and_blocks_local_bin_hijack(self) -> None:
        # Reproduce exact scenario: worker cloned origin at commit A, then origin adds commit B.
        # Worker has `--local-bin cand=...`, yet resolving Git-pinned commit B MUST ignore
        # `--local-bin`, detect commit B is missing locally, run `git fetch`, and checkout B!
        origin_repo = self.tmp_path / "origin_repo"
        origin_repo.mkdir()
        git_run(origin_repo, "init")
        git_run(origin_repo, "config", "user.email", "test@example.com")
        git_run(origin_repo, "config", "user.name", "Test")
        (origin_repo / "ver.txt").write_text("commit-A\n", encoding="utf-8")
        git_run(origin_repo, "add", "ver.txt")
        git_run(origin_repo, "commit", "-m", "A")
        sha_a = git_run(origin_repo, "rev-parse", "HEAD").lower()

        worker_repo = self.tmp_path / "worker_repo"
        subprocess.check_call(
            ["git", "clone", str(origin_repo), str(worker_repo)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        # Add commit B to origin AFTER worker cloned!
        (origin_repo / "ver.txt").write_text("commit-B\n", encoding="utf-8")
        git_run(origin_repo, "add", "ver.txt")
        git_run(origin_repo, "commit", "-m", "B")
        sha_b = git_run(origin_repo, "rev-parse", "HEAD").lower()
        self.assertNotEqual(sha_a, sha_b)
        self.assertIsNone(mc.resolve_git_commit(sha_b, worker_repo, require_local_object=True))

        hijack_bin = self.tmp_path / ("hijack.exe" if sys.platform == "win32" else "hijack")
        hijack_bin.write_bytes(b"hijack-binary")

        mgr = mc.WorkerEngineManager(
            repo_dir=worker_repo,
            work_dir=self.tmp_path / "worker_work",
            preset="native",
            local_bins={"cand": hijack_bin, "base": hijack_bin},
            build_jobs=1,
        )
        built_worktree_heads: list[str] = []

        def stub_build_worktree(wt: Path) -> Path:
            built_worktree_heads.append(git_run(wt, "rev-parse", "HEAD").lower())
            out_bin = wt / ("built_engine.exe" if sys.platform == "win32" else "built_engine")
            out_bin.write_bytes(f"built-from-{built_worktree_heads[-1]}".encode("utf-8"))
            return out_bin

        mgr._build_worktree = stub_build_worktree  # type: ignore[method-assign]
        path_b, digest_b, src_b = mgr.resolve(sha_b, commit=sha_b, label="cand", engine_kind="git")
        self.assertEqual(src_b, f"git:{sha_b}")
        self.assertEqual(built_worktree_heads, [sha_b])
        self.assertNotEqual(path_b, hijack_bin)
        self.assertEqual(digest_b, hashlib.sha256(f"built-from-{sha_b}".encode("utf-8")).hexdigest())

        # Verify external mode enforces allowed_sha256 on worker side too
        hijack_sha = mt.sha256_file(hijack_bin)
        with self.assertRaises(RuntimeError):
            mgr.resolve("cand", label="cand", engine_kind="external", allowed_sha256={"*": [SHA_A]})
        p_ext, s_ext, src_ext = mgr.resolve(
            "cand", label="cand", engine_kind="external", allowed_sha256={"*": [hijack_sha]}
        )
        self.assertEqual(p_ext, hijack_bin)
        self.assertEqual(s_ext, hijack_sha)
        self.assertEqual(src_ext, f"external:cand:{hijack_sha[:12]}")

    def test_upfront_nnue_pinning_and_forbidding_nnuefile_override(self) -> None:
        w1_file = self.tmp_path / "weight_v1.bin.lz4"
        w2_file = self.tmp_path / "weight_v2.bin.lz4"
        w1_file.write_bytes(b"nnue-weight-v1-content")
        w2_file.write_bytes(b"nnue-weight-v2-different")
        w1_sha = mt.sha256_file(w1_file).lower()
        w2_sha = mt.sha256_file(w2_file).lower()

        # 1. Fishtest/OpenBench rule: NNUE job MUST pin nnue_sha256 at creation!
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "name": "missing-nnue-sha",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                    "no_nnue": False,
                }
            )

        # 2. Forbid ANY NNUE weight option override inside per-side UCI options (any casing, internal or file path)
        for bad_opts in (
            {"NNUEFile": "<internal>"},
            {"nnuefile": str(w2_file)},
            {"NNUEBlackFile": "<internal>"},
            {"nnueblackfile": str(w2_file)},
            {"NNUEWhiteFile": "<internal>"},
            {"nnuewhitefile": str(w2_file)},
            {"NNUEBlackFile": str(w2_file), "NNUEWhiteFile": str(w2_file)},
            {"Rule": "standard"},
            {"rule": "freestyle"},
        ):
            for no_nnue, pinned_sha in ((False, w1_sha), (True, None)):
                with self.assertRaises(ValueError):
                    self.store.create_sprt_job(
                        {
                            "name": "nnue-override-forbidden",
                            "base_ref": COMMIT_A,
                            "cand_ref": COMMIT_B,
                            "cand_opts": bad_opts,
                            "nnue_sha256": pinned_sha,
                            "mode": "movetime",
                            "openings": str(self.book),
                            "max_pairs": 2,
                            "no_nnue": no_nnue,
                        }
                    )

        # 3. Coordinator pins w1_sha upfront: skips wrong-weight worker on claim AND rejects on submit!
        created = self.store.create_sprt_job(
            {
                "name": "nnue-upfront-pin",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "nnue_sha256": w1_sha,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 1,
                "no_nnue": False,
            }
        )
        jid = created["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=1, max_threads=1, has_nnue=True, nnue_sha256=w1_sha)
        t0 = c1["tasks"][0]
        # Submitting cand_nnue_mode=classical on an NNUE job MUST fail!
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w1",
                jid,
                [make_git_result(t0["task_idx"], t0["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=w1_sha, cand_nnue_mode="classical", cand_nnue_sha256=None)],
            )
        # Valid NNUE result matching pinned w1_sha succeeds
        ok = self.store.submit_results(
            "w1",
            jid,
            [make_git_result(t0["task_idx"], t0["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=w1_sha, cand_nnue_mode="nnue", cand_nnue_sha256=w1_sha)],
        )
        self.assertEqual(ok["accepted"], 1)

        # Worker w2 with a different weight w2_sha is skipped on claim AND rejected on submit!
        skip_claim = self.store.claim_tasks("w2", max_tasks=1, max_threads=1, has_nnue=True, nnue_sha256=w2_sha)
        self.assertIsNone(skip_claim["job"])
        c2 = self.store.claim_tasks("w2", max_tasks=1, max_threads=1)
        t1 = c2["tasks"][0]
        with self.assertRaises(ValueError):
            self.store.submit_results(
                "w2",
                jid,
                [make_git_result(t1["task_idx"], t1["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=w2_sha, cand_nnue_mode="nnue", cand_nnue_sha256=w2_sha)],
            )

    def test_fault_takes_priority_over_sibling_bad_result_in_same_batch(self) -> None:
        # Even if a mixed batch contains BOTH a bad/mismatched non-fault record AND a verified
        # engine crash on another pair, the fault MUST take absolute priority and invalidate the job!
        created = self.store.create_sprt_job(
            {
                "name": "fault-priority-mixed-batch",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "nnue_sha256": SHA_A,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": False,
            }
        )
        jid = created["job_id"]
        cl = self.store.claim_tasks("w1", max_tasks=2, max_threads=2, has_nnue=True, nnue_sha256=SHA_A)
        t0, t1 = cl["tasks"][0], cl["tasks"][1]
        resp = self.store.submit_results(
            "w1",
            jid,
            [
                make_git_result(t0["task_idx"], t0["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=SHA_B, cand_nnue_mode="nnue", cand_nnue_sha256=SHA_B),
                {"task_idx": t1["task_idx"], "lease_epoch": t1["lease_epoch"], "fault": "engine segfault rc=-11"},
            ],
        )
        self.assertEqual(resp["job_status"], "INVALID")
        self.assertEqual(resp["accepted"], 1)
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["status"], "INVALID")
        self.assertIn("engine segfault rc=-11", detail["fault_reason"])

    def test_schema_migration_from_legacy_task_leases_classifies_superseded_leases_as_expired(self) -> None:
        # Reproduce upgrading a pre-c1b15db (4f393bd-style) SQLite DB where:
        # - `task_leases` had NO `state` / `settled_at` columns
        # - `jobs` had NO `draining_since` column
        # - Pair 0 had epoch 1 (worker-A, expired/superseded) and epoch 2 (worker-B, done)
        legacy_db = self.tmp_path / "legacy_4f393bd.db"
        conn = sqlite3.connect(str(legacy_db))
        conn.executescript(
            """
            CREATE TABLE workers (
                worker_id TEXT PRIMARY KEY, name TEXT NOT NULL, platform TEXT NOT NULL, arch TEXT NOT NULL,
                isa TEXT NOT NULL DEFAULT '', cpu_count INTEGER NOT NULL DEFAULT 1,
                max_threads INTEGER NOT NULL DEFAULT 1, slots INTEGER NOT NULL DEFAULT 1,
                busy_slots INTEGER NOT NULL DEFAULT 0, current_job_id TEXT, last_nps INTEGER NOT NULL DEFAULT 0,
                pairs_done INTEGER NOT NULL DEFAULT 0, last_seen REAL NOT NULL, status TEXT NOT NULL DEFAULT 'online'
            );
            CREATE TABLE jobs (
                job_id TEXT PRIMARY KEY, name TEXT NOT NULL, kind TEXT NOT NULL, status TEXT NOT NULL,
                priority INTEGER NOT NULL DEFAULT 0, required_threads INTEGER NOT NULL DEFAULT 1,
                created_at REAL NOT NULL, started_at REAL, finished_at REAL,
                config_json TEXT NOT NULL, summary_json TEXT NOT NULL, fault_reason TEXT, pending_decision TEXT
            );
            CREATE TABLE tasks (
                job_id TEXT NOT NULL, task_idx INTEGER NOT NULL, matchup_id INTEGER NOT NULL DEFAULT 0,
                pair_idx INTEGER NOT NULL, opening_id TEXT NOT NULL, opening_moves_json TEXT NOT NULL,
                state TEXT NOT NULL DEFAULT 'pending', lease_worker TEXT, lease_epoch INTEGER NOT NULL DEFAULT 0,
                lease_expires_at REAL, attempts INTEGER NOT NULL DEFAULT 0, result_json TEXT, completed_at REAL,
                PRIMARY KEY (job_id, task_idx)
            );
            CREATE TABLE job_trajectory (
                job_id TEXT NOT NULL, prefix_pairs INTEGER NOT NULL, llr REAL NOT NULL, elo REAL NOT NULL,
                elo_err95 REAL NOT NULL, PRIMARY KEY (job_id, prefix_pairs)
            );
            CREATE TABLE task_leases (
                job_id TEXT NOT NULL, task_idx INTEGER NOT NULL, lease_epoch INTEGER NOT NULL,
                worker_id TEXT NOT NULL, issued_at REAL NOT NULL,
                PRIMARY KEY (job_id, task_idx, lease_epoch)
            );
            """
        )
        old_ts = time.time() - 5000.0
        cfg = {
            "base_kind": "git", "base_ref": COMMIT_A, "base_commit": COMMIT_A, "base_allowed_sha256": None,
            "cand_kind": "git", "cand_ref": COMMIT_B, "cand_commit": COMMIT_B, "cand_allowed_sha256": None,
            "use_nnue": False, "nnue_sha256": None, "lease_ttl_s": 30.0, "max_pairs": 1, "min_pairs": 1,
            "mode": "movetime", "movetime": 50, "elo0": 0.0, "elo1": 20.0, "alpha": 0.05, "beta": 0.05,
        }
        summary = {"sprt": {"pairs": 1, "status": "H1_ACCEPTED"}, "prefix_pairs": 1, "prefix_frozen": True}
        for jid in ("job-mig-reconcile", "job-mig-timeout"):
            conn.execute(
                "INSERT INTO jobs VALUES (?, ?, 'sprt', 'draining', 0, 1, ?, ?, NULL, ?, ?, NULL, 'H1_ACCEPTED')",
                (jid, jid, old_ts, old_ts, json.dumps(cfg), json.dumps(summary)),
            )
            conn.execute(
                "INSERT INTO tasks VALUES (?, 0, 0, 0, 'op_0', '[\"7,7\"]', 'done', 'worker-B', 2, NULL, 2, '{}', ?)",
                (jid, old_ts + 10.0),
            )
            conn.execute("INSERT INTO task_leases VALUES (?, 0, 1, 'worker-A', ?)", (jid, old_ts))
            conn.execute("INSERT INTO task_leases VALUES (?, 0, 2, 'worker-B', ?)", (jid, old_ts + 5.0))
        conn.commit()
        conn.close()

        # Open with upgraded ClusterStore -> migration MUST mark epoch 1 'expired', epoch 2 'settled',
        # and backfill `draining_since`!
        migrated = mc.ClusterStore(legacy_db)
        try:
            st1 = migrated.conn.execute(
                "SELECT state FROM task_leases WHERE job_id='job-mig-reconcile' AND lease_epoch=1"
            ).fetchone()["state"]
            st2 = migrated.conn.execute(
                "SELECT state FROM task_leases WHERE job_id='job-mig-reconcile' AND lease_epoch=2"
            ).fetchone()["state"]
            self.assertEqual(st1, "expired")
            self.assertEqual(st2, "settled")

            # 1. Clean late reconciliation by worker-A settles epoch 1 -> job finalizes to H1_ACCEPTED!
            r_rec = migrated.submit_results(
                "worker-A", "job-mig-reconcile", [make_git_result(0, 1, pair_bin=2, wins=0, draws=2, losses=0)]
            )
            self.assertEqual(r_rec["job_status"], "H1_ACCEPTED")

            # 2. Unreconciled job past draining_since + lease_ttl transitions cleanly to INVALID!
            _ = migrated.get_overview()
            self.assertEqual(migrated.get_job_detail("job-mig-timeout")["status"], "INVALID")
        finally:
            migrated.close()

    def test_worker_skips_incompatible_nnue_job_and_runs_queued_classical_job(self) -> None:
        nnue_job = self.store.create_sprt_job(
            {
                "name": "high-prio-nnue",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "priority": 10,
                "nnue_sha256": SHA_A,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "no_nnue": False,
            }
        )
        cls_job = self.store.create_sprt_job(
            {
                "name": "queued-classical",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "priority": 0,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "no_nnue": True,
            }
        )
        # Classical-only worker (has_nnue=False) and wrong-weight worker (SHA_B) MUST skip nnue_job
        # without bumping nnue_job's lease_epoch and immediately claim cls_job!
        cl1 = self.store.claim_tasks("w-classical", max_tasks=2, max_threads=2, has_nnue=False, nnue_sha256=None)
        self.assertIsNotNone(cl1["job"])
        self.assertEqual(cl1["job"]["job_id"], cls_job["job_id"])
        cl2 = self.store.claim_tasks("w-wrong-nnue", max_tasks=2, max_threads=2, has_nnue=True, nnue_sha256=SHA_B)
        self.assertIsNotNone(cl2["job"])
        self.assertEqual(cl2["job"]["job_id"], cls_job["job_id"])

        row = self.store.conn.execute(
            "SELECT state, lease_epoch FROM tasks WHERE job_id=? AND task_idx=0",
            (nnue_job["job_id"],),
        ).fetchone()
        self.assertEqual(row["state"], "pending")
        self.assertEqual(row["lease_epoch"], 0)

    def test_build_worktree_uses_built_engine_path_for_debug_preset(self) -> None:
        wt = self.tmp_path / "wt_debug"
        build_dir = wt / "build" / "cmake" / "debug"
        bin_dir = build_dir / "bin" / "debug"
        bin_dir.mkdir(parents=True)
        debug_exe = bin_dir / ("momok_debug.exe" if sys.platform == "win32" else "momok_debug")
        debug_exe.write_bytes(b"debug-engine")
        (build_dir / "engine-path-Debug.txt").write_text(str(debug_exe) + "\n", encoding="utf-8")
        # Provide minimal CMakePresets.json so mt.build_configuration resolves 'debug' -> 'Debug'
        (wt / "CMakePresets.json").write_text(
            json.dumps({
                "version": 3,
                "configurePresets": [{"name": "debug", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}],
                "buildPresets": [{"name": "debug-build", "configurePreset": "debug", "configuration": "Debug"}],
            }),
            encoding="utf-8",
        )
        mgr = mc.WorkerEngineManager(
            repo_dir=REPO_ROOT,
            work_dir=self.tmp_path / "w_dbg",
            preset="debug",
            local_bins={},
            build_jobs=1,
        )
        orig_run = subprocess.run
        subprocess.run = lambda *a, **kw: subprocess.CompletedProcess(a[0], 0)  # type: ignore[assignment]
        try:
            located = mgr._build_worktree(wt)
        finally:
            subprocess.run = orig_run
        self.assertEqual(located.resolve(), debug_exe.resolve())

    def test_default_build_jobs_respects_max_threads_budget(self) -> None:
        orig_cpus = mt.available_cpus
        mt.available_cpus = lambda: 16  # type: ignore[assignment]
        try:
            args_default = mc.build_parser().parse_args(
                [
                    "worker",
                    "--server", "http://127.0.0.1:8765",
                    "--work-dir", str(self.tmp_path / "w1"),
                    "--nnue", "<internal>",
                    "--max-threads", "1",
                    "--slots", "1",
                ]
            )
            w_default = mc.ClusterWorker(args_default)
            self.assertEqual(w_default.engine_mgr.build_jobs, 1)

            args_override = mc.build_parser().parse_args(
                [
                    "worker",
                    "--server", "http://127.0.0.1:8765",
                    "--work-dir", str(self.tmp_path / "w2"),
                    "--nnue", "<internal>",
                    "--max-threads", "1",
                    "--slots", "1",
                    "--build-jobs", "4",
                ]
            )
            w_override = mc.ClusterWorker(args_override)
            self.assertEqual(w_override.engine_mgr.build_jobs, 4)
        finally:
            mt.available_cpus = orig_cpus  # type: ignore[assignment]

    def test_multithread_job_filtering(self) -> None:
        self.store.create_sprt_job(
            {
                "name": "smp-4t",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "tc": "10+0.1",
                "threads": 4,
                "openings": str(self.book),
                "max_pairs": 6,
                "batch_size": 2,
                "no_nnue": True,
            }
        )
        c_small = self.store.claim_tasks(
            "small-2t", max_tasks=4, max_threads=2, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        self.assertIsNone(c_small["job"])
        c_big = self.store.claim_tasks(
            "big-8t", max_tasks=10, max_threads=8, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        self.assertIsNotNone(c_big["job"])
        self.assertEqual(len(c_big["tasks"]), 4)

    def test_tournament_bradley_terry_and_crosstable(self) -> None:
        participants = [
            mc.parse_participant_spec(f"v1-1T|{COMMIT_A}|Threads=1"),
            mc.parse_participant_spec(f"v2-2T|{COMMIT_B}|Threads=2"),
            mc.parse_participant_spec(f"v3-4T|{COMMIT_C}|Threads=4"),
        ]
        created = self.store.create_tournament_job(
            {
                "name": "scaling-ladder",
                "format": "round-robin",
                "participants": participants,
                "pairs_per_matchup": 2,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(self.book),
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        self.assertEqual(created["total_tasks"], 6)

        claim = self.store.claim_tasks(
            "w-4t", max_tasks=10, max_threads=8, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        claim2 = self.store.claim_tasks(
            "w-4t", max_tasks=10, max_threads=8, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        all_tasks = claim["tasks"] + claim2["tasks"]
        self.assertEqual(len(all_tasks), 6)

        # Matchups: 0=(p1=v1,p2=v2), 1=(p1=v1,p2=v3), 2=(p1=v2,p2=v3)
        # In play_opening_pair: base=p2, cand=p1
        matchup_commits = {0: (COMMIT_B, COMMIT_A), 1: (COMMIT_C, COMMIT_A), 2: (COMMIT_C, COMMIT_B)}
        results = []
        for t in all_tasks:
            mid = t["matchup_id"]
            b_commit, c_commit = matchup_commits[mid]
            if mid in (0, 1):
                rec = make_git_result(
                    t["task_idx"], t["lease_epoch"],
                    pair_bin=0, wins=0, draws=0, losses=2,
                    base_commit=b_commit, cand_commit=c_commit, matchup_id=mid,
                )
            else:
                rec = make_git_result(
                    t["task_idx"], t["lease_epoch"],
                    pair_bin=1, wins=0, draws=1, losses=1,
                    base_commit=b_commit, cand_commit=c_commit, matchup_id=mid,
                )
            rec["reference_nps"] = mt.REFERENCE_NPS["classical"]
            results.append(rec)

        resp = self.store.submit_results("w-4t", jid, results)
        self.assertEqual(resp["job_status"], "COMPLETED")
        detail = self.store.get_job_detail(jid)
        rankings = detail["tournament"]["rankings"]
        self.assertEqual([r["label"] for r in rankings], ["v3-4T", "v2-2T", "v1-1T"])
        self.assertEqual(rankings[2]["elo"], 0.0)
        self.assertGreater(rankings[0]["elo"], rankings[1]["elo"])
        self.assertGreater(rankings[1]["elo"], rankings[2]["elo"])

    def test_pinned_reference_nps_upgrade_compatibility(self) -> None:
        # 1. Clock-mode scaled SPRT pins reference_nps and blocks legacy workers lacking 'pinned_reference_nps'.
        nnue_sha = "1" * 64
        created = self.store.create_sprt_job(
            {
                "name": "ref-nps-pin",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "openings": str(self.book),
                "max_pairs": 4,
                "min_pairs": 4,
                "nnue_sha256": nnue_sha,
            }
        )
        jid = created["job_id"]
        self.assertEqual(created["tc"], mt.PRESETS["stc"]["tc"])
        self.assertEqual(created["elo1"], mt.PRESETS["stc"]["elo1"])
        self.assertEqual(created["reference_nps"], mt.REFERENCE_NPS["nnue"])

        old_claim = self.store.claim_tasks(
            "old-w",
            max_tasks=2,
            max_threads=1,
            has_nnue=True,
            nnue_sha256=nnue_sha,
            worker_capabilities=["draw_grace", "standard_rule", "renju_rule"],
        )
        self.assertIsNone(old_claim["job"])

        new_claim = self.store.claim_tasks(
            "new-w",
            max_tasks=1,
            max_threads=1,
            has_nnue=True,
            nnue_sha256=nnue_sha,
            worker_capabilities=mc.WORKER_CAPABILITIES,
        )
        self.assertIsNotNone(new_claim["job"])
        self.assertEqual(new_claim["job"]["config"]["reference_nps"], mt.REFERENCE_NPS["nnue"])
        t0 = new_claim["tasks"][0]

        # Submitting wrong reference_nps or inconsistent tc_scale must be rejected.
        bad_ref = make_git_result(
            t0["task_idx"], t0["lease_epoch"],
            base_nnue_mode="nnue", base_nnue_sha256=nnue_sha,
            cand_nnue_mode="nnue", cand_nnue_sha256=nnue_sha,
        )
        bad_ref.update(reference_nps=mc.LEGACY_REFERENCE_NPS["nnue"], worker_nps=450000, tc_scale=0.4844)
        with self.assertRaises(ValueError):
            self.store.submit_results("new-w", jid, [bad_ref])

        bad_scale = dict(bad_ref)
        bad_scale.update(reference_nps=mt.REFERENCE_NPS["nnue"], worker_nps=450000, tc_scale=0.4844)
        with self.assertRaises(ValueError):
            self.store.submit_results("new-w", jid, [bad_scale])

        good_res = dict(bad_ref)
        good_res.update(reference_nps=mt.REFERENCE_NPS["nnue"], worker_nps=450000, tc_scale=1.0)
        sub = self.store.submit_results("new-w", jid, [good_res])
        self.assertEqual(sub["accepted"], 1)

        # 2. Legacy pre-upgrade DB (clock job missing reference_nps) with an ALREADY-LEASED task:
        #    - Backfills LEGACY_REFERENCE_NPS and records the in-flight legacy lease.
        #    - In-flight legacy worker submitting WITHOUT reference_nps (valid LEGACY tc_scale) is ACCEPTED.
        #    - New lease claimed AFTER upgrade still strictly requires reference_nps == LEGACY_REFERENCE_NPS.
        legacy_db = self.tmp_path / "legacy_ref_nps.db"
        st1 = mc.ClusterStore(legacy_db)
        ljid = st1.create_sprt_job(
            {
                "name": "legacy-inflight",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "openings": str(self.book),
                "max_pairs": 3,
                "min_pairs": 3,
                "nnue_sha256": nnue_sha,
            }
        )["job_id"]
        # Simulate pre-upgrade state: remove reference_nps, lease task 0 (epoch 1) to old-wA, expire it,
        # and reassign task 0 (epoch 2) to old-wB so task_leases has BOTH expired epoch 1 AND open epoch 2.
        with st1._tx():
            row = st1.conn.execute("SELECT config_json FROM jobs WHERE job_id=?", (ljid,)).fetchone()
            cfg = json.loads(row["config_json"])
            cfg.pop("reference_nps", None)
            st1.conn.execute("UPDATE jobs SET config_json=? WHERE job_id=?", (json.dumps(cfg), ljid))
        cl_pre_a = st1.claim_tasks(
            "old-wA",
            max_tasks=1,
            max_threads=1,
            has_nnue=True,
            nnue_sha256=nnue_sha,
            worker_capabilities=["standard_rule", "renju_rule"],
        )
        self.assertIsNotNone(cl_pre_a["job"])
        pre_t0_e1 = cl_pre_a["tasks"][0]
        with st1._tx():
            st1.conn.execute(
                "UPDATE tasks SET lease_expires_at=? WHERE job_id=? AND task_idx=?",
                (mc.utc_now() - 10.0, ljid, pre_t0_e1["task_idx"]),
            )
        cl_pre_b = st1.claim_tasks(
            "old-wB",
            max_tasks=1,
            max_threads=1,
            has_nnue=True,
            nnue_sha256=nnue_sha,
            worker_capabilities=["standard_rule", "renju_rule"],
        )
        self.assertIsNotNone(cl_pre_b["job"])
        pre_t0_e2 = cl_pre_b["tasks"][0]
        self.assertEqual(pre_t0_e2["task_idx"], pre_t0_e1["task_idx"])
        self.assertEqual(pre_t0_e2["lease_epoch"], 2)
        st1.close()

        st2 = mc.ClusterStore(legacy_db)
        try:
            detail = st2.get_job_detail(ljid)
            self.assertEqual(detail["config"]["reference_nps"], mc.LEGACY_REFERENCE_NPS["nnue"])
            self.assertEqual(
                detail["config"].get("legacy_in_flight_leases"),
                {str(pre_t0_e1["task_idx"]): [1, 2]},
            )
            # In-flight legacy worker B (epoch 2) submits WITHOUT reference_nps -> accepted cleanly.
            legacy_res_b = make_git_result(
                pre_t0_e2["task_idx"],
                pre_t0_e2["lease_epoch"],
                base_nnue_mode="nnue",
                base_nnue_sha256=nnue_sha,
                cand_nnue_mode="nnue",
                cand_nnue_sha256=nnue_sha,
            )
            legacy_res_b.update(
                worker_nps=436000,
                tc_scale=round(mc.LEGACY_REFERENCE_NPS["nnue"] / 436000, 4),
            )
            sub_legacy_b = st2.submit_results("old-wB", ljid, [legacy_res_b])
            self.assertEqual(sub_legacy_b["accepted"], 1)
            self.assertEqual(sub_legacy_b["job_status"], "running")

            # Reconnected legacy worker A submits late expired epoch 1 WITHOUT reference_nps -> reconciles expired lease!
            legacy_res_a = make_git_result(
                pre_t0_e1["task_idx"],
                pre_t0_e1["lease_epoch"],
                base_nnue_mode="nnue",
                base_nnue_sha256=nnue_sha,
                cand_nnue_mode="nnue",
                cand_nnue_sha256=nnue_sha,
            )
            legacy_res_a.update(
                worker_nps=436000,
                tc_scale=round(mc.LEGACY_REFERENCE_NPS["nnue"] / 436000, 4),
            )
            st2.submit_results("old-wA", ljid, [legacy_res_a])
            lrow_e1 = st2.conn.execute(
                "SELECT state FROM task_leases WHERE job_id=? AND task_idx=? AND lease_epoch=1",
                (ljid, pre_t0_e1["task_idx"]),
            ).fetchone()
            self.assertEqual(lrow_e1["state"], "settled")

            # New worker claims next task after upgrade -> pinned to LEGACY_REFERENCE_NPS and MUST report it.
            cl = st2.claim_tasks(
                "new-w",
                max_tasks=1,
                max_threads=1,
                has_nnue=True,
                nnue_sha256=nnue_sha,
                worker_capabilities=mc.WORKER_CAPABILITIES,
            )
            self.assertEqual(cl["job"]["config"]["reference_nps"], mc.LEGACY_REFERENCE_NPS["nnue"])
            t1 = cl["tasks"][0]
            missing_ref_new = make_git_result(
                t1["task_idx"],
                t1["lease_epoch"],
                base_nnue_mode="nnue",
                base_nnue_sha256=nnue_sha,
                cand_nnue_mode="nnue",
                cand_nnue_sha256=nnue_sha,
            )
            missing_ref_new.update(
                worker_nps=436000,
                tc_scale=round(mc.LEGACY_REFERENCE_NPS["nnue"] / 436000, 4),
            )
            with self.assertRaises(ValueError):
                st2.submit_results("new-w", ljid, [missing_ref_new])
        finally:
            st2.close()

        # 3. Worker started with --no-tc-scaling omits 'pinned_reference_nps' capability so it never
        #    claims a scaled clock job (while remaining eligible for unscaled/movetime/nodes jobs).
        w_args = mc.build_parser().parse_args(
            [
                "worker",
                "--server",
                "http://127.0.0.1:8765",
                "--work-dir",
                str(self.tmp_path / "w_notc"),
                "--no-tc-scaling",
            ]
        )
        worker_notc = mc.ClusterWorker(w_args)
        self.assertNotIn("pinned_reference_nps", worker_notc.capabilities)
        claim_notc = self.store.claim_tasks(
            "notc-w",
            max_tasks=1,
            max_threads=1,
            has_nnue=True,
            nnue_sha256=nnue_sha,
            worker_capabilities=worker_notc.capabilities,
        )
        self.assertIsNone(claim_notc["job"])

        # 4. New submitter fails fast against an old Coordinator lacking 'pinned_reference_nps'.
        with unittest.mock.patch.object(
            mc,
            "http_json",
            return_value={"ok": True, "protocol_version": 2, "capabilities": ["standard_rule", "renju_rule"]},
        ):
            with self.assertRaises(RuntimeError) as ctx:
                mc.ensure_coordinator_supports_rule(
                    "http://127.0.0.1:8765", "freestyle", None, extra_caps=("pinned_reference_nps",)
                )
            self.assertIn("pinned_reference_nps", str(ctx.exception))


class ClusterHTTPAndEndToEndTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.tmp_path = Path(self.tmp.name)
        self.book = write_tiny_openings(self.tmp_path / "book.json", 6)
        self.token = "secret-test-token"
        self.store = mc.ClusterStore(self.tmp_path / "http_cluster.db")
        self.srv = mc.ClusterHTTPServer(("127.0.0.1", 0), self.store, self.token)
        self.port = self.srv.server_address[1]
        self.url = f"http://127.0.0.1:{self.port}"
        self.thread = threading.Thread(target=self.srv.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.srv.shutdown()
        self.srv.server_close()
        self.store.close()
        self.tmp.cleanup()

    def test_non_loopback_requires_token_and_default_is_loopback(self) -> None:
        args = mc.build_parser().parse_args(["server"])
        self.assertEqual(args.host, "127.0.0.1")
        with self.assertRaises(ValueError):
            mc.ClusterHTTPServer(("0.0.0.0", 0), self.store, token="")

    def test_dashboard_html_and_auth(self) -> None:
        with urlrequest.urlopen(self.url + "/", timeout=5) as resp:
            html = resp.read().decode("utf-8")
            self.assertEqual(resp.status, 200)
            self.assertIn("Momoku 多节点评测与锦标赛看板", html)
        ov = mc.http_json(self.url, "/api/overview")
        self.assertEqual(ov["stats"]["online_workers"], 0)

        with self.assertRaises(RuntimeError) as ctx:
            mc.http_json(self.url, "/api/jobs", "POST", {"kind": "sprt"}, token="wrong")
        self.assertIn("401", str(ctx.exception))

        out = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "auth-ok",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "no_nnue": True,
            },
            token=self.token,
        )
        self.assertIn("job_id", out)
        can = mc.http_json(self.url, f"/api/jobs/{out['job_id']}/cancel", "POST", {}, token=self.token)
        self.assertEqual(can["status"], "CANCELLED")

    def test_worker_keeps_leases_until_submit_confirmed_and_completes_e2e(self) -> None:
        dummy_bin = self.tmp_path / ("dummy.exe" if sys.platform == "win32" else "dummy")
        dummy_bin.write_bytes(b"mock-binary")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        out = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "tournament",
                "name": "e2e-mini",
                "format": "round-robin",
                "participants": [
                    {"label": "engA", "kind": "external", "ref": "engA", "allowed_sha256": {my_plat: dummy_sha}, "threads": 1, "opts": {}},
                    {"label": "engB", "kind": "external", "ref": "engB", "allowed_sha256": {my_plat: dummy_sha}, "threads": 1, "opts": {}},
                ],
                "pairs_per_matchup": 2,
                "mode": "movetime",
                "movetime": 10,
                "openings": str(self.book),
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )
        jid = out["job_id"]

        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--name", "test-node",
                "--work-dir", str(self.tmp_path / "work"),
                "--local-bin", f"engA={dummy_bin}",
                "--local-bin", f"engB={dummy_bin}",
                "--max-threads", "2",
                "--slots", "2",
                "--poll", "0.05",
                "--no-tc-scaling",
                "--max-loops", "3",
            ]
        )
        worker = mc.ClusterWorker(args)
        worker._submit_retry_delays = (0.02, 0.02, 0.02)  # type: ignore[attr-defined]
        seen_active_during_resolve: list[int] = []
        seen_active_during_submit: list[int] = []
        orig_resolve = worker.engine_mgr.resolve
        orig_http_json = mc.http_json
        submit_calls = 0

        def spy_resolve(*r_args: object, **r_kwargs: object) -> tuple[Path, str, str]:
            with worker._state_lock:
                seen_active_during_resolve.append(len(worker._active_tasks))
            return orig_resolve(*r_args, **r_kwargs)  # type: ignore[arg-type]

        def flaky_http_json(
            base_url: str, path: str, method: str = "GET", payload: dict[str, object] | None = None,
            token: str | None = None, timeout: float = 30.0
        ) -> dict[str, object]:
            nonlocal submit_calls
            if path == "/api/tasks/submit":
                submit_calls += 1
                with worker._state_lock:
                    seen_active_during_submit.append(len(worker._active_tasks))
                if submit_calls == 1:
                    raise RuntimeError("simulated transient disconnect on first submit")
            return orig_http_json(base_url, path, method, payload, token, timeout)

        worker.engine_mgr.resolve = spy_resolve  # type: ignore[method-assign]
        orig_play = mt.play_opening_pair

        def fake_play_opening_pair(**kwargs: object) -> dict[str, object]:
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 3,
                "cand_wins": 1,
                "draws": 1,
                "cand_losses": 0,
                "game_cand_black": {"winner": "black", "end": "five", "forfeit": None, "plies": 30, "search": [{"depth": 10, "nodes": 5000, "ms": 10.0}]},
                "game_cand_white": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 108, "search": [{"depth": 11, "nodes": 6000, "ms": 10.0}]},
            }

        mt.play_opening_pair = fake_play_opening_pair  # type: ignore[assignment]
        mc.http_json = flaky_http_json  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
            mc.http_json = orig_http_json  # type: ignore[assignment]

        # Leases MUST be active during resolve AND remain active during failed submit + retry!
        self.assertTrue(seen_active_during_resolve and all(n == 2 for n in seen_active_during_resolve))
        self.assertTrue(len(seen_active_during_submit) >= 2 and all(n >= 1 for n in seen_active_during_submit))
        with worker._state_lock:
            self.assertEqual(len(worker._active_tasks), 0)

        detail = mc.http_json(self.url, f"/api/jobs/{jid}")
        self.assertEqual(detail["status"], "COMPLETED")
        self.assertEqual(detail["done_tasks"], 2)
        self.assertEqual(detail["tournament"]["rankings"][0]["label"], "engA")
        ov = mc.http_json(self.url, "/api/overview")
        self.assertEqual(ov["stats"]["online_workers"], 1)
        self.assertEqual(ov["workers"][0]["pairs_done"], 2)

    def test_persisted_fault_spool_invalidates_even_after_reassignment_and_h1(self) -> None:
        # Reproduce exact disconnect sequence:
        # 1. Single-slot worker A claims pair 0 and catches an engine crash (`fault`).
        # 2. Persistent network disconnect causes submit retries to fail -> fault stays spooled on disk.
        # 3. Pair 0 lease expires; worker B claims epoch 2 and finishes 53 double-wins -> job reaches H1_ACCEPTED.
        # 4. Worker A restarts/reconnects from same work_dir -> retransmits spooled epoch-1 fault
        #    -> Coordinator verifies original lease in `task_leases` and retroactively marks job INVALID!
        big_book = write_tiny_openings(self.tmp_path / "big_book.json", 64)
        dummy_bin = self.tmp_path / ("dummy_f.exe" if sys.platform == "win32" else "dummy_f")
        dummy_bin.write_bytes(b"mock-fault-binary")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        out = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "fault-spool-repro",
                "preset": "stc",
                "elo1": 20.0,
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(big_book),
                "min_pairs": 20,
                "max_pairs": 53,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )
        jid = out["job_id"]
        work_dir_a = self.tmp_path / "work_a"
        args_a = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--name", "node-A",
                "--worker-id", "worker-A-fixed",
                "--work-dir", str(work_dir_a),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "1",
            ]
        )
        worker_a = mc.ClusterWorker(args_a)
        worker_a._submit_retry_delays = (0.01, 0.01)  # type: ignore[attr-defined]
        orig_play = mt.play_opening_pair
        orig_http_json = mc.http_json

        def crashing_play(**kwargs: object) -> dict[str, object]:
            raise RuntimeError("cand engine crashed rc=-11")

        def disconnect_on_submit(
            base_url: str, path: str, method: str = "GET", payload: dict[str, object] | None = None,
            token: str | None = None, timeout: float = 30.0
        ) -> dict[str, object]:
            if path == "/api/tasks/submit":
                raise RuntimeError("simulated persistent network outage")
            return orig_http_json(base_url, path, method, payload, token, timeout)

        mt.play_opening_pair = crashing_play  # type: ignore[assignment]
        mc.http_json = disconnect_on_submit  # type: ignore[assignment]
        try:
            worker_a.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
            mc.http_json = orig_http_json  # type: ignore[assignment]

        # Spooled fault MUST persist on disk inside server-scoped spool dir AND remain in _active_tasks!
        spool_files = list(worker_a.pending_dir.glob("*.json"))
        self.assertEqual(len(spool_files), 1)
        with worker_a._state_lock:
            self.assertIn((jid, 0, 1), worker_a._active_tasks)

        # Expire pair 0's lease; worker B takes epoch 2 and finishes all 53 double-wins.
        # Because worker A's expired epoch-1 lease is UNRECONCILED, Coordinator MUST NOT
        # publish H1_ACCEPTED yet — it holds the job in 'draining' (provisional H1_ACCEPTED)!
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                (time.time() - 5.0, jid),
            )
        self.store.upsert_worker_heartbeat({"worker_id": "worker-B", "platform": platform.system(), "arch": platform.machine()})
        claimed_all = []
        while True:
            cl = self.store.claim_tasks("worker-B", max_tasks=30, max_threads=30)
            if not cl["job"]:
                break
            claimed_all.extend(cl["tasks"])
        self.assertEqual(len(claimed_all), 53)
        self.assertEqual(claimed_all[0]["task_idx"], 0)
        self.assertEqual(claimed_all[0]["lease_epoch"], 2)
        res_53 = [
            {
                "task_idx": t["task_idx"],
                "lease_epoch": t["lease_epoch"],
                "pair_bin": 4,
                "wins": 2,
                "draws": 0,
                "losses": 0,
                "base_source": f"external:base:{dummy_sha[:12]}",
                "cand_source": f"external:cand:{dummy_sha[:12]}",
                "base_sha256": dummy_sha,
                "cand_sha256": dummy_sha,
                "base_nnue_mode": "classical",
                "base_nnue_sha256": None,
                "cand_nnue_mode": "classical",
                "cand_nnue_sha256": None,
            }
            for t in claimed_all
        ]
        r_b = self.store.submit_results("worker-B", jid, res_53)
        self.assertEqual(r_b["job_status"], "draining")
        self.assertEqual(self.store.get_job_detail(jid)["pending_decision"], "H1_ACCEPTED")

        # Forged worker C (never held a lease) CANNOT invalidate the job!
        r_forge = self.store.submit_results(
            "worker-C-forged", jid, [{"task_idx": 0, "lease_epoch": 1, "fault": "fake crash"}]
        )
        self.assertEqual(r_forge["rejected"], 1)
        self.assertEqual(self.store.get_job_detail(jid)["status"], "draining")

        # Worker A reconnects (even as a brand-new worker instance reading same work_dir!)
        # and drains its persisted spool -> Coordinator immediately marks the job INVALID!
        args_a_restart = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--name", "node-A",
                "--work-dir", str(work_dir_a),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "1",
            ]
        )
        worker_a2 = mc.ClusterWorker(args_a_restart)
        self.assertTrue(worker_a2._drain_pending_spool(retries=0))
        self.assertEqual(list(worker_a2.pending_dir.glob("*.json")), [])
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["status"], "INVALID")
        self.assertIn("cand engine crashed rc=-11", detail["fault_reason"])

    def test_cancel_stops_queued_unstarted_pair_before_playing(self) -> None:
        dummy_bin = self.tmp_path / ("dummy_c.exe" if sys.platform == "win32" else "dummy_c")
        dummy_bin.write_bytes(b"mock-cancel-binary")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        out = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "cancel-mid-batch",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )
        jid = out["job_id"]
        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--name", "single-slot",
                "--work-dir", str(self.tmp_path / "work_c"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "2",
            ]
        )
        worker = mc.ClusterWorker(args)
        played_pairs: list[int] = []
        orig_play = mt.play_opening_pair

        def cancel_during_first_pair(**kwargs: object) -> dict[str, object]:
            played_pairs.append(int(kwargs["pair_idx"]))  # type: ignore[arg-type]
            # Cancel job on Coordinator & deliver cancel signal via heartbeat during pair 0!
            mc.http_json(self.url, f"/api/jobs/{jid}/cancel", "POST", {}, token=self.token)
            worker._send_heartbeat()
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 2,
                "cand_wins": 0,
                "draws": 2,
                "cand_losses": 0,
                "game_cand_black": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
                "game_cand_white": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
            }

        mt.play_opening_pair = cancel_during_first_pair  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # Single-slot worker claimed 2 pairs, but pair 1 MUST NOT enter play_opening_pair after cancel!
        self.assertEqual(played_pairs, [0])
        self.assertEqual(self.store.get_job_detail(jid)["status"], "CANCELLED")

    def test_unreconciled_expired_lease_holds_draining_until_reconciled_or_timeout(self) -> None:
        big_book = write_tiny_openings(self.tmp_path / "rec_book.json", 64)
        for scenario in ("timeout", "clean_reconcile"):
            created = self.store.create_sprt_job(
                {
                    "name": f"reconcile-{scenario}",
                    "preset": "stc",
                    "elo1": 20.0,
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(big_book),
                    "min_pairs": 20,
                    "max_pairs": 53,
                    "batch_size": 1,
                    "lease_ttl_s": 30.0,
                    "no_nnue": True,
                }
            )
            jid = created["job_id"]
            c_a = self.store.claim_tasks("worker-A", max_tasks=1, max_threads=1)
            self.assertEqual(c_a["tasks"][0]["lease_epoch"], 1)

            # Expire worker-A's lease during running -> moves to 'expired' in task_leases
            with self.store._tx():
                self.store.conn.execute(
                    "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                    (time.time() - 5.0, jid),
                )
            claimed_b = []
            while True:
                cl = self.store.claim_tasks("worker-B", max_tasks=30, max_threads=30)
                if not cl["job"] or cl["job"]["job_id"] != jid:
                    break
                claimed_b.extend(cl["tasks"])
            self.assertEqual(len(claimed_b), 53)
            r_b = self.store.submit_results(
                "worker-B",
                jid,
                [make_git_result(t["task_idx"], t["lease_epoch"]) for t in claimed_b],
            )
            # NEVER publish H1_ACCEPTED while worker-A's expired epoch-1 lease is unreconciled!
            self.assertEqual(r_b["job_status"], "draining")
            self.assertEqual(self.store.get_job_detail(jid)["status"], "draining")
            self.assertEqual(self.store.get_job_detail(jid)["pending_decision"], "H1_ACCEPTED")

            if scenario == "timeout":
                # Simulate worker-A staying offline past draining reconciliation timeout
                with self.store._tx():
                    self.store.conn.execute(
                        "UPDATE jobs SET draining_since = ? WHERE job_id = ?",
                        (time.time() - 60.0, jid),
                    )
                _ = self.store.get_overview()
                detail = self.store.get_job_detail(jid)
                self.assertEqual(detail["status"], "INVALID")
                self.assertIn("unreconciled expired lease", detail["fault_reason"])
            else:
                # Worker-A returns a clean (fault-free) late result -> reconciles epoch 1 -> H1_ACCEPTED!
                r_late = self.store.submit_results(
                    "worker-A",
                    jid,
                    [make_git_result(0, 1, pair_bin=2, wins=0, draws=2, losses=0)],
                )
                self.assertEqual(r_late["accepted"], 0)
                self.assertEqual(r_late["rejected"], 1)
                self.assertEqual(r_late["job_status"], "H1_ACCEPTED")
                self.assertEqual(self.store.get_job_detail(jid)["status"], "H1_ACCEPTED")

    def test_setup_backoff_expires_and_worker_resumes_job_cleanly(self) -> None:
        # Verify temporary setup backoff (`_job_skip_until`) does NOT poison `_cancel_jobs`:
        # once backoff expires and the worker has the right weight, it claims & plays the job!
        w_good = self.tmp_path / "good_weight.bin.lz4"
        w_good.write_bytes(b"good-weight-content")
        good_sha = mt.sha256_file(w_good).lower()
        dummy_bin = self.tmp_path / ("dummy_bk.exe" if sys.platform == "win32" else "dummy_bk")
        dummy_bin.write_bytes(b"mock-backoff-engine")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        out = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "backoff-resume",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "nnue_sha256": good_sha,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(self.book),
                "min_pairs": 10,
                "max_pairs": 2,
                "batch_size": 1,
                "no_nnue": False,
                "no_tc_scaling": False,
            },
            token=self.token,
        )
        jid = out["job_id"]
        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--name", "node-recover",
                "--work-dir", str(self.tmp_path / "work_recover"),
                "--nnue", str(w_good),
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--max-loops", "3",
            ]
        )
        worker = mc.ClusterWorker(args)
        # Simulate temporary backoff recorded from an earlier transient setup error
        worker._job_skip_until[jid] = time.monotonic() - 1.0

        probed_paths: list[Path | None] = []
        played_count = 0
        orig_probe = mt.measure_concurrent_nps
        orig_play = mt.play_opening_pair

        def spy_probe(bin_path: Path, nnue_path: Path | None, concurrency: int = 1, depth: int = 14) -> dict[str, object]:
            probed_paths.append(nnue_path)
            return {"median_nps": 400000, "nnue_info": "(AVX2)"}

        def spy_play(**kwargs: object) -> dict[str, object]:
            nonlocal played_count
            played_count += 1
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 2,
                "cand_wins": 0,
                "draws": 2,
                "cand_losses": 0,
                "game_cand_black": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
                "game_cand_white": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
            }

        mt.measure_concurrent_nps = spy_probe  # type: ignore[assignment]
        mt.play_opening_pair = spy_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.measure_concurrent_nps = orig_probe  # type: ignore[assignment]
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        self.assertEqual(played_count, 2)
        self.assertEqual(len(probed_paths), 1)
        self.assertEqual(probed_paths[0].resolve(), worker.nnue_path.resolve())  # type: ignore[union-attr]
        self.assertEqual(probed_paths[0].parent.resolve(), worker.nnue_cache_dir.resolve())  # type: ignore[union-attr]
        self.assertEqual(mt.sha256_file(probed_paths[0]).lower(), good_sha)  # type: ignore[arg-type]
        self.assertEqual(self.store.get_job_detail(jid)["status"], "INCONCLUSIVE")

    def test_legacy_flat_spool_warns_and_adopts_explicitly(self) -> None:
        # Reproduce upgrading a pre-isolation worker that left flat `pending_submits/*.json`
        # without `server_url`. Must warn loudly without silently sending to wrong server,
        # and recover cleanly when `--adopt-legacy-spool` is explicitly passed!
        created = self.store.create_sprt_job(
            {
                "name": "legacy-spool-target",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
            }
        )
        jid = created["job_id"]
        cl = self.store.claim_tasks("legacy-w1", max_tasks=1, max_threads=1)
        t0 = cl["tasks"][0]

        work_dir = self.tmp_path / "legacy_work"
        flat_dir = work_dir / "pending_submits"
        flat_dir.mkdir(parents=True)
        legacy_file = flat_dir / f"{jid}__0__e{t0['lease_epoch']}.json"
        legacy_file.write_text(
            json.dumps({
                "job_id": jid,
                "worker_id": "legacy-w1",
                "result": {"task_idx": 0, "lease_epoch": t0["lease_epoch"], "fault": "legacy crash"},
            }),
            encoding="utf-8",
        )

        # 1. Without --adopt-legacy-spool: prints clear warning to stderr and does NOT touch/send file!
        buf = io.StringIO()
        args_warn = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--work-dir", str(work_dir),
                "--nnue", "<internal>",
                "--max-threads", "1",
                "--slots", "1",
            ]
        )
        with contextlib.redirect_stderr(buf):
            w_warn = mc.ClusterWorker(args_warn)
        self.assertIn("legacy un-scoped spool file", buf.getvalue())
        self.assertIn("--adopt-legacy-spool", buf.getvalue())
        self.assertTrue(legacy_file.is_file())
        self.assertTrue(w_warn._drain_pending_spool(retries=0))
        self.assertEqual(self.store.get_job_detail(jid)["status"], "running")

        # 2. With --adopt-legacy-spool: explicitly adopts onto self.url & retransmits fault -> INVALID!
        args_adopt = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--work-dir", str(work_dir),
                "--nnue", "<internal>",
                "--max-threads", "1",
                "--slots", "1",
                "--adopt-legacy-spool",
            ]
        )
        w_adopt = mc.ClusterWorker(args_adopt)
        self.assertFalse(legacy_file.is_file())
        self.assertTrue(w_adopt._drain_pending_spool(retries=0))
        detail = self.store.get_job_detail(jid)
        self.assertEqual(detail["status"], "INVALID")
        self.assertIn("legacy crash", detail["fault_reason"])

    def test_pending_spool_isolated_per_coordinator_url(self) -> None:
        shared_work_dir = self.tmp_path / "shared_work"
        args_a = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-shared",
                "--work-dir", str(shared_work_dir),
                "--nnue", "<internal>",
                "--max-threads", "1",
                "--slots", "1",
            ]
        )
        worker_a = mc.ClusterWorker(args_a)
        worker_a._save_pending_result("job-only-on-A", {"task_idx": 0, "lease_epoch": 1, "fault": "crash on A"})
        self.assertEqual(len(list(worker_a.pending_dir.glob("*.json"))), 1)

        # Start a second Coordinator B on a different port, pointing a worker with the SAME --work-dir at B
        store_b = mc.ClusterStore(self.tmp_path / "coord_b.db")
        srv_b = mc.ClusterHTTPServer(("127.0.0.1", 0), store_b, self.token)
        url_b = f"http://127.0.0.1:{srv_b.server_address[1]}"
        t_b = threading.Thread(target=srv_b.serve_forever, daemon=True)
        t_b.start()
        try:
            args_b = mc.build_parser().parse_args(
                [
                    "worker",
                    "--server", url_b,
                    "--token", self.token,
                    "--worker-id", "w-shared",
                    "--work-dir", str(shared_work_dir),
                    "--nnue", "<internal>",
                    "--max-threads", "1",
                    "--slots", "1",
                ]
            )
            worker_b = mc.ClusterWorker(args_b)
            self.assertNotEqual(worker_a.pending_dir, worker_b.pending_dir)

            sent_urls: list[str] = []
            orig_http = mc.http_json

            def spy_http(
                base_url: str, path: str, method: str = "GET", payload: dict[str, object] | None = None,
                token: str | None = None, timeout: float = 30.0
            ) -> dict[str, object]:
                sent_urls.append(f"{base_url}{path}")
                return orig_http(base_url, path, method, payload, token, timeout)

            mc.http_json = spy_http  # type: ignore[assignment]
            try:
                self.assertTrue(worker_b._drain_pending_spool(retries=0))
            finally:
                mc.http_json = orig_http  # type: ignore[assignment]

            # Switching --server to Coordinator B MUST NOT replay A's spooled fault to B!
            self.assertEqual(sent_urls, [])
            # And A's spool file remains safely intact for when worker reconnects to A!
            self.assertEqual(len(list(worker_a.pending_dir.glob("*.json"))), 1)
        finally:
            srv_b.shutdown()
            srv_b.server_close()
            store_b.close()

    def test_empty_exception_fault_malformed_sibling_and_spool_400_split(self) -> None:
        dummy_bin = self.tmp_path / ("dummy_ef.exe" if sys.platform == "win32" else "dummy_ef")
        dummy_bin.write_bytes(b"mock-empty-exc")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        # 1. Empty-message exception (`TimeoutError()`) in _play_one_task produces non-empty fault
        #    and invalidates the job instead of triggering HTTP 400!
        j1 = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "empty-exc-fault",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]
        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--work-dir", str(self.tmp_path / "work_ef"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "1",
            ]
        )
        worker = mc.ClusterWorker(args)
        orig_play = mt.play_opening_pair

        def empty_timeout_play(**kwargs: object) -> dict[str, object]:
            raise TimeoutError()

        mt.play_opening_pair = empty_timeout_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
        d1 = self.store.get_job_detail(j1)
        self.assertEqual(d1["status"], "INVALID")
        self.assertIn("TimeoutError", d1["fault_reason"])

        # 2. Mixed batch with a malformed sibling (`fault: ""` / missing fields) AND a verified fault
        #    MUST STILL invalidate the job immediately in PASS 1!
        j2 = self.store.create_sprt_job(
            {
                "name": "malformed-sibling-with-fault",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": True,
            }
        )["job_id"]
        cl2 = self.store.claim_tasks("w-mix", max_tasks=2, max_threads=2)
        t0, t1 = cl2["tasks"][0], cl2["tasks"][1]
        r2 = self.store.submit_results(
            "w-mix",
            j2,
            [
                {"task_idx": t0["task_idx"], "lease_epoch": t0["lease_epoch"], "fault": ""},
                {"task_idx": t1["task_idx"], "lease_epoch": t1["lease_epoch"], "fault": "real segfault"},
            ],
        )
        self.assertEqual(r2["job_status"], "INVALID")
        self.assertIn("real segfault", self.store.get_job_detail(j2)["fault_reason"])

        # 3. _flush_pending_submit splits a multi-item batch on HTTP 400, reports the unsubmittable
        #    lease fault fail-closed to the coordinator, and quarantines the bad file so the node unblocks!
        j3 = self.store.create_sprt_job(
            {
                "name": "spool-400-split",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": True,
            }
        )["job_id"]
        cl3 = self.store.claim_tasks("w-split", max_tasks=2, max_threads=2)
        s0, s1 = cl3["tasks"][0], cl3["tasks"][1]
        args_sp = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-split",
                "--work-dir", str(self.tmp_path / "work_split"),
                "--nnue", "<internal>",
                "--max-threads", "1",
                "--slots", "1",
            ]
        )
        w_sp = mc.ClusterWorker(args_sp)
        bad_item = {"task_idx": s0["task_idx"], "lease_epoch": s0["lease_epoch"], "fault": ""}
        good_item = make_git_result(s1["task_idx"], s1["lease_epoch"])
        w_sp._save_pending_result(j3, bad_item)
        w_sp._save_pending_result(j3, good_item)
        drained_all = w_sp._drain_pending_spool(retries=0)
        self.assertTrue(drained_all)
        # Coordinator received explicit lease fault for s0 -> j3 is INVALID, pending_dir is empty,
        # and the bad record is quarantined under rejected/ for audit!
        self.assertEqual(self.store.get_job_detail(j3)["status"], "INVALID")
        self.assertEqual(list(w_sp.pending_dir.glob("*.json")), [])
        q_files = [p.name for p in w_sp.rejected_dir.glob("*.json")]
        self.assertEqual(len(q_files), 1)
        self.assertIn(f"__{s0['task_idx']}__e{s0['lease_epoch']}.json", q_files[0])

    def test_heartbeat_renews_lease_with_jobs_authoritative_ttl(self) -> None:
        j_long = self.store.create_sprt_job(
            {
                "name": "ltc-long-ttl",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "lease_ttl_s": 1800.0,
                "no_nnue": True,
            }
        )["job_id"]
        j_short = self.store.create_sprt_job(
            {
                "name": "stc-short-ttl",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "lease_ttl_s": 60.0,
                "no_nnue": True,
            }
        )["job_id"]
        cl_long = self.store.claim_tasks("w-ttl", max_tasks=1, max_threads=1)
        cl_short = self.store.claim_tasks("w-ttl", max_tasks=1, max_threads=1, skip_job_ids=[j_long])
        t_long = cl_long["tasks"][0]
        t_short = cl_short["tasks"][0]

        before = time.time()
        # Worker advertises a mismatched lease_ttl_s=30.0 (or 900.0): Coordinator MUST use each job's TTL!
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-ttl",
                "lease_ttl_s": 30.0,
                "active_tasks": [
                    [j_long, t_long["task_idx"], t_long["lease_epoch"]],
                    [j_short, t_short["task_idx"], t_short["lease_epoch"]],
                ],
            }
        )
        exp_long = self.store.conn.execute(
            "SELECT lease_expires_at FROM tasks WHERE job_id=? AND task_idx=?", (j_long, t_long["task_idx"])
        ).fetchone()["lease_expires_at"]
        exp_short = self.store.conn.execute(
            "SELECT lease_expires_at FROM tasks WHERE job_id=? AND task_idx=?", (j_short, t_short["task_idx"])
        ).fetchone()["lease_expires_at"]
        self.assertGreater(exp_long - before, 1700.0)
        self.assertLess(exp_short - before, 120.0)
        self.assertGreater(exp_short - before, 45.0)

    def test_worker_blocks_claim_when_spool_undrained_and_keeps_multi_epoch_tasks(self) -> None:
        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-spool-gate",
                "--work-dir", str(self.tmp_path / "work_gate"),
                "--nnue", "<internal>",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--max-loops", "2",
            ]
        )
        worker = mc.ClusterWorker(args)
        # Seed two epochs for the same (job_id, task_idx) -> set tracks both independently!
        worker._save_pending_result("job-ep", {"task_idx": 0, "lease_epoch": 1, "fault": "epoch1 crash"})
        worker._save_pending_result("job-ep", {"task_idx": 0, "lease_epoch": 2, "fault": "epoch2 crash"})
        with worker._state_lock:
            self.assertIn(("job-ep", 0, 1), worker._active_tasks)
            self.assertIn(("job-ep", 0, 2), worker._active_tasks)
        worker._delete_pending_result("job-ep", 0, 2)
        with worker._state_lock:
            self.assertIn(("job-ep", 0, 1), worker._active_tasks)
            self.assertNotIn(("job-ep", 0, 2), worker._active_tasks)

        # While _drain_pending_spool fails, run() MUST NOT call /api/tasks/claim!
        claim_calls: list[str] = []
        orig_http = mc.http_json

        def block_submit_http(
            base_url: str, path: str, method: str = "GET", payload: dict[str, object] | None = None,
            token: str | None = None, timeout: float = 30.0
        ) -> dict[str, object]:
            if path == "/api/tasks/submit":
                raise RuntimeError("coordinator submit temporarily unavailable")
            if path == "/api/tasks/claim":
                claim_calls.append(path)
            return orig_http(base_url, path, method, payload, token, timeout)

        mc.http_json = block_submit_http  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mc.http_json = orig_http  # type: ignore[assignment]
        self.assertEqual(claim_calls, [])

    def test_parse_kv_and_participant_spec_edge_cases(self) -> None:
        lead_zero_sha = "0" + "1" * 63
        p = mc.parse_participant_spec(f"ext|bin|sha256={lead_zero_sha},sha256={SHA_B},Threads=2,Hash=64")
        self.assertEqual(p["kind"], "external")
        self.assertEqual(p["threads"], 2)
        self.assertEqual(p["opts"], {"Hash": 64})
        self.assertEqual(p["allowed_sha256"]["*"], [lead_zero_sha, SHA_B])

        # Same-case conflicting Threads & duplicate keys MUST fail
        with self.assertRaises(ValueError):
            mc.parse_participant_spec(f"eng|{COMMIT_A}|Threads=1,Threads=4")
        with self.assertRaises(ValueError):
            mc.parse_participant_spec(f"eng|{COMMIT_A}|Threads=1|extra-segment")
        with self.assertRaises(ValueError):
            mc.parse_kv_pairs(["Threads=1", "Threads=4"])
        with self.assertRaises(ValueError):
            mc.parse_kv_pairs(["Hash=32", "hash=64"])

    def test_job_validation_and_http_error_status_mapping(self) -> None:
        # Invalid SPRT parameters
        for bad_patch in (
            {"alpha": 0.6, "beta": 0.6},
            {"elo0": 10.0, "elo1": 10.0},
            {"elo0": 20.0, "elo1": 0.0},
            {"preset": "nonexistent"},
            {"mode": "invalid_mode"},
            {"threads": 0},
            {"min_pairs": 0},
            {"lease_ttl_s": 5.0},
        ):
            spec = {
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "no_nnue": True,
            }
            spec.update(bad_patch)
            with self.assertRaises(ValueError, msg=f"expected ValueError for {bad_patch}"):
                self.store.create_sprt_job(spec)

        # Duplicate / empty participant labels in tournament
        with self.assertRaises(ValueError):
            self.store.create_tournament_job(
                {
                    "participants": [
                        {"label": "dup", "ref": COMMIT_A},
                        {"label": "dup", "ref": COMMIT_B},
                    ],
                    "mode": "movetime",
                    "openings": str(self.book),
                    "no_nnue": True,
                }
            )
        with self.assertRaises(ValueError):
            self.store.create_tournament_job(
                {
                    "participants": [
                        {"label": "  ", "ref": COMMIT_A},
                        {"label": "ok", "ref": COMMIT_B},
                    ],
                    "mode": "movetime",
                    "openings": str(self.book),
                    "no_nnue": True,
                }
            )

        # HTTP status code mapping: missing keys -> 400 (NOT 404), non-dict JSON -> 400,
        # missing openings -> 400, duplicate job_id -> 409, unknown job -> 404!
        with self.assertRaises(mc.HTTPClientError) as ctx_claim:
            mc.http_json(self.url, "/api/tasks/claim", "POST", {}, token=self.token)
        self.assertEqual(ctx_claim.exception.status_code, 400)

        with self.assertRaises(mc.HTTPClientError) as ctx_list:
            mc.http_json(self.url, "/api/jobs", "POST", [], token=self.token)  # type: ignore[arg-type]
        self.assertEqual(ctx_list.exception.status_code, 400)

        with self.assertRaises(mc.HTTPClientError) as ctx_openings:
            mc.http_json(
                self.url,
                "/api/jobs",
                "POST",
                {
                    "kind": "sprt",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(self.tmp_path / "does_not_exist.json"),
                    "no_nnue": True,
                },
                token=self.token,
            )
        self.assertEqual(ctx_openings.exception.status_code, 400)

        fixed_payload = {
            "kind": "sprt",
            "job_id": "dup-id-test",
            "base_ref": COMMIT_A,
            "cand_ref": COMMIT_B,
            "mode": "movetime",
            "openings": str(self.book),
            "max_pairs": 2,
            "no_nnue": True,
        }
        mc.http_json(self.url, "/api/jobs", "POST", fixed_payload, token=self.token)
        with self.assertRaises(mc.HTTPClientError) as ctx_dup:
            mc.http_json(self.url, "/api/jobs", "POST", fixed_payload, token=self.token)
        self.assertEqual(ctx_dup.exception.status_code, 409)

        with self.assertRaises(mc.HTTPClientError) as ctx_404:
            mc.http_json(self.url, "/api/jobs/no-such-job/cancel", "POST", {}, token=self.token)
        self.assertEqual(ctx_404.exception.status_code, 404)

    def test_bare_git_repo_resolution_and_stale_worktree_prune(self) -> None:
        src_repo = self.tmp_path / "src_repo"
        src_repo.mkdir()
        git_run(src_repo, "init")
        git_run(src_repo, "config", "user.email", "test@example.com")
        git_run(src_repo, "config", "user.name", "Test")
        (src_repo / "a.txt").write_text("hello\n", encoding="utf-8")
        git_run(src_repo, "add", "a.txt")
        git_run(src_repo, "commit", "-m", "init")
        sha = git_run(src_repo, "rev-parse", "HEAD").lower()

        bare_repo = self.tmp_path / "bare_repo.git"
        subprocess.check_call(
            ["git", "clone", "--bare", str(src_repo), str(bare_repo)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        # Bare repo has no `.git` subdirectory yet MUST resolve commits cleanly!
        self.assertEqual(mc.resolve_git_commit("HEAD", bare_repo, require_local_object=True), sha)

        # Create a worktree and manually delete its directory to simulate a crashed/stale worktree
        work_dir = self.tmp_path / "wt_prune_work"
        mgr = mc.WorkerEngineManager(
            repo_dir=src_repo, work_dir=work_dir, preset="native", local_bins={}, build_jobs=1
        )
        stale_wt = work_dir / f"wt_{sha[:12]}_native"
        subprocess.check_call(
            ["git", "-C", str(src_repo), "worktree", "add", "--detach", str(stale_wt), sha],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        # Remove directory directly without `git worktree remove` -> leaves stale git worktree metadata!
        import shutil as _shutil
        _shutil.rmtree(stale_wt)

        def stub_build(wt: Path) -> Path:
            out_bin = wt / ("eng.exe" if sys.platform == "win32" else "eng")
            out_bin.write_bytes(b"ok-bin")
            return out_bin

        mgr._build_worktree = stub_build  # type: ignore[method-assign]
        p, _, src = mgr.resolve(sha, commit=sha, label="base", engine_kind="git")
        self.assertTrue(p.is_file())
        self.assertEqual(src, f"git:{sha}")

    def test_worker_missing_nnue_nps_probe_depth_preset_defaults_and_dashboard_html(self) -> None:
        # 1. Explicit nonexistent --nnue MUST raise FileNotFoundError instead of silently continuing
        bad_args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--work-dir", str(self.tmp_path / "w_bad_nnue"),
                "--nnue", str(self.tmp_path / "nonexistent_weight.bin.lz4"),
            ]
        )
        with self.assertRaises(FileNotFoundError):
            mc.ClusterWorker(bad_args)

        # 2. _probe_worker_nps uses mt.NPS_PROBE_DEPTH (16), matching REFERENCE_NPS calibration
        ok_args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--work-dir", str(self.tmp_path / "w_probe_depth"),
                "--nnue", "<internal>",
            ]
        )
        w = mc.ClusterWorker(ok_args)
        seen_depths: list[int] = []
        orig_probe = mt.measure_concurrent_nps

        def spy_probe(bin_path: Path, nnue_path: Path | None, concurrency: int = 1, depth: int = 16) -> dict[str, object]:
            seen_depths.append(depth)
            return {"median_nps": 500000}

        mt.measure_concurrent_nps = spy_probe  # type: ignore[assignment]
        try:
            nps = w._probe_worker_nps(Path("dummy"), SHA_A, use_nnue=False, load_concurrency=2)
        finally:
            mt.measure_concurrent_nps = orig_probe  # type: ignore[assignment]
        self.assertEqual(nps, 500000)
        self.assertEqual(seen_depths, [mt.NPS_PROBE_DEPTH])

        # 3. _flush_pending_submit breaks immediately after first failure when _stop_event is set
        w._stop_event.set()
        w._submit_retry_delays = (0.01, 0.01, 0.01)  # type: ignore[attr-defined]
        attempts = 0
        orig_http = mc.http_json

        def fail_http(*a: object, **kw: object) -> dict[str, object]:
            nonlocal attempts
            attempts += 1
            raise RuntimeError("down")

        mc.http_json = fail_http  # type: ignore[assignment]
        try:
            ok = w._flush_pending_submit("j-stop", [{"task_idx": 0, "lease_epoch": 1, "fault": "x"}], retries=5)
        finally:
            mc.http_json = orig_http  # type: ignore[assignment]
        self.assertFalse(ok)
        self.assertEqual(attempts, 1)

        # 4. Preset defaults for --nodes / --movetime when omitted on CLI (LTC -> 60000 nodes / 400 ms)
        cli_ltc = mc.build_parser().parse_args(
            ["submit-sprt", "--server", self.url, "--preset", "ltc", "--base-ref", COMMIT_A, "--cand-ref", COMMIT_B, "--no-nnue"]
        )
        self.assertIsNone(cli_ltc.nodes)
        self.assertIsNone(cli_ltc.movetime)
        ltc_job = self.store.create_sprt_job(
            {
                "preset": "ltc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": cli_ltc.nodes,
                "movetime": cli_ltc.movetime,
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
            }
        )
        ltc_cfg = self.store.get_job_detail(ltc_job["job_id"])["config"]
        self.assertEqual(ltc_cfg["nodes"], mt.PRESETS["ltc"]["nodes"])
        self.assertEqual(ltc_cfg["movetime"], mt.PRESETS["ltc"]["movetime"])

        # 5. Dashboard HTML includes tournament fault banner, draining auto-select, and stale-job reset
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn('id="tour-fault"', html)
        self.assertIn("sessionStorage.removeItem('momoku-cluster-job')", html)
        self.assertIn("j.status === 'draining'", html)

    def test_disk_full_spool_failure_still_reports_fault_and_never_releases_as_settled(self) -> None:
        dummy_bin = self.tmp_path / ("dummy_df.exe" if sys.platform == "win32" else "dummy_df")
        dummy_bin.write_bytes(b"mock-disk-full")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        # Scenario A: disk full on _save_pending_result, coordinator online -> fault is STILL reported!
        j_online = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "disk-full-online",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]
        args_a = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-df-online",
                "--work-dir", str(self.tmp_path / "work_df_a"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "1",
            ]
        )
        w_a = mc.ClusterWorker(args_a)

        def disk_full_save(jid: str, res: dict[str, object]) -> None:
            raise OSError("No space left on device")

        w_a._save_pending_result = disk_full_save  # type: ignore[method-assign]
        orig_play = mt.play_opening_pair

        def crashing_play(**kwargs: object) -> dict[str, object]:
            raise RuntimeError("engine crashed rc=-11")

        mt.play_opening_pair = crashing_play  # type: ignore[assignment]
        try:
            w_a.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
        d_online = self.store.get_job_detail(j_online)
        self.assertEqual(d_online["status"], "INVALID")
        self.assertIn("engine crashed rc=-11", d_online["fault_reason"])

        # Scenario B: BOTH disk full AND coordinator submit offline -> worker exit MUST NOT
        # release the faulted lease as unstarted/settled, so 53 later double-wins CANNOT publish H1!
        big_book = write_tiny_openings(self.tmp_path / "df_book.json", 64)
        j_offline = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "disk-full-offline",
                "preset": "stc",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(big_book),
                "min_pairs": 20,
                "max_pairs": 53,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]
        args_b = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-df-offline",
                "--work-dir", str(self.tmp_path / "work_df_b"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "1",
            ]
        )
        w_b = mc.ClusterWorker(args_b)
        w_b._submit_retry_delays = (0.01,)  # type: ignore[attr-defined]
        w_b._save_pending_result = disk_full_save  # type: ignore[method-assign]
        orig_http = mc.http_json

        def offline_submit_http(
            base_url: str, path: str, method: str = "GET", payload: dict[str, object] | None = None,
            token: str | None = None, timeout: float = 30.0
        ) -> dict[str, object]:
            if path == "/api/tasks/submit":
                raise RuntimeError("network outage during disk-full")
            return orig_http(base_url, path, method, payload, token, timeout)

        mt.play_opening_pair = crashing_play  # type: ignore[assignment]
        mc.http_json = offline_submit_http  # type: ignore[assignment]
        try:
            w_b.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
            mc.http_json = orig_http  # type: ignore[assignment]

        # Lease (j_offline, 0, 1) MUST NOT have been released/settled on worker shutdown!
        l_state = self.store.conn.execute(
            "SELECT state FROM task_leases WHERE job_id=? AND task_idx=0 AND lease_epoch=1",
            (j_offline,),
        ).fetchone()["state"]
        self.assertEqual(l_state, "open")

        # Expire epoch 1; another worker submits 53 double-wins -> MUST stay 'draining', NEVER H1_ACCEPTED!
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                (time.time() - 5.0, j_offline),
            )
        self.store.upsert_worker_heartbeat({"worker_id": "w-clean", "platform": platform.system(), "arch": platform.machine()})
        claimed = []
        while True:
            cl = self.store.claim_tasks("w-clean", max_tasks=30, max_threads=30)
            if not cl["job"] or cl["job"]["job_id"] != j_offline:
                break
            claimed.extend(cl["tasks"])
        self.assertEqual(len(claimed), 53)
        res_53 = [
            {
                "task_idx": t["task_idx"],
                "lease_epoch": t["lease_epoch"],
                "pair_bin": 4,
                "wins": 2,
                "draws": 0,
                "losses": 0,
                "base_source": f"external:base:{dummy_sha[:12]}",
                "cand_source": f"external:cand:{dummy_sha[:12]}",
                "base_sha256": dummy_sha,
                "cand_sha256": dummy_sha,
                "base_nnue_mode": "classical",
                "base_nnue_sha256": None,
                "cand_nnue_mode": "classical",
                "cand_nnue_sha256": None,
            }
            for t in claimed
        ]
        r53 = self.store.submit_results("w-clean", j_offline, res_53)
        self.assertEqual(r53["job_status"], "draining")

    def test_replacing_local_nnue_after_worker_start_uses_isolated_verified_copy(self) -> None:
        w_file = self.tmp_path / "live_weight.bin.lz4"
        w_file.write_bytes(b"weight-A-original-bytes")
        sha_a = mt.sha256_file(w_file).lower()

        dummy_bin = self.tmp_path / ("dummy_nn.exe" if sys.platform == "win32" else "dummy_nn")
        dummy_bin.write_bytes(b"mock-nnue-engine")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        jid = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "nnue-toctou-guard",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "nnue_sha256": sha_a,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(self.book),
                "min_pairs": 10,
                "max_pairs": 1,
                "batch_size": 1,
                "no_nnue": False,
                "no_tc_scaling": False,
            },
            token=self.token,
        )["job_id"]

        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--work-dir", str(self.tmp_path / "work_toctou"),
                "--nnue", str(w_file),
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--max-loops", "2",
            ]
        )
        worker = mc.ClusterWorker(args)

        # Overwrite the original --nnue path with DIFFERENT weight B AFTER worker startup!
        w_file.write_bytes(b"weight-B-mutated-after-startup")
        sha_b = mt.sha256_file(w_file).lower()
        self.assertNotEqual(sha_a, sha_b)

        seen_probe_digests: list[str] = []
        seen_play_digests: list[tuple[str, str]] = []
        seen_probe_paths: list[Path] = []
        seen_play_paths: list[Path] = []
        orig_probe = mt.measure_concurrent_nps
        orig_play = mt.play_opening_pair

        def spy_probe(bin_path: Path, nnue_path: Path | None, concurrency: int = 1, depth: int = 16) -> dict[str, object]:
            assert nnue_path is not None
            seen_probe_paths.append(nnue_path.resolve())
            seen_probe_digests.append(mt.sha256_file(nnue_path).lower())
            return {"median_nps": 300000}

        def spy_play(**kwargs: object) -> dict[str, object]:
            b_opt = Path(str(kwargs["base_opts"]["NNUEFile"])).resolve()  # type: ignore[index]
            c_opt = Path(str(kwargs["cand_opts"]["NNUEFile"])).resolve()  # type: ignore[index]
            seen_play_paths.append(b_opt)
            seen_play_digests.append((mt.sha256_file(b_opt).lower(), mt.sha256_file(c_opt).lower()))
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 2,
                "cand_wins": 0,
                "draws": 2,
                "cand_losses": 0,
                "game_cand_black": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
                "game_cand_white": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
            }

        mt.measure_concurrent_nps = spy_probe  # type: ignore[assignment]
        mt.play_opening_pair = spy_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.measure_concurrent_nps = orig_probe  # type: ignore[assignment]
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # Probe, play (both sides), and reported digest MUST all use the isolated sha_a copy!
        self.assertEqual(seen_probe_digests, [sha_a])
        self.assertEqual(seen_play_digests, [(sha_a, sha_a)])
        self.assertEqual(seen_probe_paths, seen_play_paths)
        self.assertNotEqual(seen_play_paths[0], w_file.resolve())
        self.assertEqual(self.store.get_job_detail(jid)["done_tasks"], 1)

        # Even if someone tampers with the staged file itself, worker detects mismatch and refuses!
        assert worker.nnue_path is not None
        worker.nnue_path.write_bytes(b"tampered-staged-copy")
        with self.assertRaises(RuntimeError):
            worker._stage_verified_nnue(worker.nnue_path, expected_sha256=sha_a)

    def test_permanently_rejected_legacy_spool_quarantines_and_unblocks_new_jobs(self) -> None:
        dummy_bin = self.tmp_path / ("dummy_q.exe" if sys.platform == "win32" else "dummy_q")
        dummy_bin.write_bytes(b"mock-quarantine")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        # 1. Create old job A, claim pair 0, then cancel job A while a legacy `fault=""` spool file remains
        j_old = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "cancelled-old-job",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]
        cl_old = self.store.claim_tasks("w-quarantine", max_tasks=1, max_threads=1)
        ep_old = cl_old["tasks"][0]["lease_epoch"]
        self.store.cancel_job(j_old)

        # 2. Create brand-new unrelated queued job B
        j_new = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "new-unrelated-job",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 10,
                "max_pairs": 1,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]

        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-quarantine",
                "--work-dir", str(self.tmp_path / "work_quarantine"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "3",
            ]
        )
        worker = mc.ClusterWorker(args)
        # Seed the legacy empty-fault record that triggers HTTP 400 on submit
        worker._save_pending_result(j_old, {"task_idx": 0, "lease_epoch": ep_old, "fault": ""})

        orig_play = mt.play_opening_pair

        def clean_play(**kwargs: object) -> dict[str, object]:
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 2,
                "cand_wins": 0,
                "draws": 2,
                "cand_losses": 0,
                "game_cand_black": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
                "game_cand_white": {"winner": None, "end": "draw_adj", "forfeit": None, "plies": 100, "search": []},
            }

        mt.play_opening_pair = clean_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # Bad record moved to rejected/, active spool empty, and new unrelated job B ran & finished!
        self.assertEqual(list(worker.pending_dir.glob("*.json")), [])
        self.assertEqual(len(list(worker.rejected_dir.glob("*.json"))), 1)
        self.assertEqual(self.store.get_job_detail(j_new)["done_tasks"], 1)
        self.assertEqual(self.store.get_job_detail(j_new)["status"], "INCONCLUSIVE")

    def test_spool_archive_failure_preserves_evidence_for_retry(self) -> None:
        args = mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token, "--worker-id", "retry",
            "--work-dir", str(self.tmp_path / "retry"), "--nnue", "<internal>", "--max-threads", "1",
        ])
        worker = mc.ClusterWorker(args)
        item = {"task_idx": 0, "lease_epoch": 1, "fault": "engine exited"}
        # A retired job gets a permanent 404 from the coordinator.
        worker._save_pending_result("retired", item)
        source = worker._spool_path("retired", 0, 1)
        original = source.read_bytes()
        with patch.object(Path, "write_text", side_effect=OSError("archive is full")):
            self.assertFalse(worker._drain_pending_spool())
        self.assertEqual(source.read_bytes(), original)
        self.assertIn(("retired", 0, 1), worker._active_tasks)
        self.assertTrue(worker._drain_pending_spool())
        self.assertFalse(source.exists())
        archived = json.loads((worker.rejected_dir / source.name).read_text(encoding="utf-8"))
        self.assertEqual(archived["result"], item)
        self.assertEqual(archived["status_code"], 404)

        damaged = worker.pending_dir / "incomplete.json"
        damaged.write_bytes(b'{"result":')
        with patch.object(Path, "read_text", side_effect=PermissionError("temporarily unreadable")):
            self.assertFalse(worker._drain_pending_spool())
        self.assertTrue(damaged.exists())
        self.assertTrue(worker._drain_pending_spool())
        self.assertEqual((worker.rejected_dir / damaged.name).read_bytes(), b'{"result":')

    def test_upgrade_preserves_pin_set_at_claim_before_first_game(self) -> None:
        db = self.tmp_path / "first-claim.db"
        store = mc.ClusterStore(db)
        try:
            job = store.create_sprt_job({
                "base_ref": COMMIT_A, "cand_ref": COMMIT_B, "nnue_sha256": SHA_A,
                "openings": str(self.book), "max_pairs": 2, "mode": "movetime",
            })["job_id"]
            lease = store.claim_tasks("first", 1, 1, has_nnue=True, nnue_sha256=SHA_A)["tasks"][0]
            # c1b15db stored the first worker's digest in config_json before any result existed.
            cfg = store.get_job_detail(job)["config"]
            cfg.update(nnue_sha256=None, effective_nnue_sha256=SHA_A)
            cfg["cand_opts"] = {"nnuefile": "/old/worker/net.bin", "Hash": 64}
            store.conn.execute("UPDATE jobs SET config_json=? WHERE job_id=?", (json.dumps(cfg), job))
        finally:
            store.close()

        upgraded = mc.ClusterStore(db)
        try:
            cfg = upgraded.get_job_detail(job)["config"]
            self.assertEqual(cfg["nnue_sha256"], SHA_A)
            self.assertEqual(cfg["cand_opts"], {"Hash": 64})
            result = make_git_result(
                lease["task_idx"], lease["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=SHA_A,
                cand_nnue_mode="nnue", cand_nnue_sha256=SHA_A,
            )
            self.assertEqual(upgraded.submit_results("first", job, [result])["accepted"], 1)
            self.assertIsNone(upgraded.claim_tasks("other", 1, 1, has_nnue=True, nnue_sha256=SHA_B)["job"])
        finally:
            upgraded.close()

    def test_legacy_c1b15db_nnue_migration_preserves_effective_sha256_and_invalidates_unpinned(self) -> None:
        legacy_db = self.tmp_path / "legacy_c1b15db.db"
        store_init = mc.ClusterStore(legacy_db)
        now = time.time()
        cfg_unpinned = {
            "preset": "stc",
            "base_kind": "git", "base_ref": COMMIT_A, "base_commit": COMMIT_A, "base_allowed_sha256": None,
            "cand_kind": "git", "cand_ref": COMMIT_B, "cand_commit": COMMIT_B, "cand_allowed_sha256": None,
            "base_opts": {}, "cand_opts": {}, "mode": "movetime", "tc": None, "nodes": 10000, "movetime": 50,
            "no_tc_scaling": True, "threads": 1, "hash_mb": 32,
            "use_nnue": True, "nnue_sha256": None,
            "elo0": 0.0, "elo1": 20.0, "alpha": 0.05, "beta": 0.05,
            "min_pairs": 20, "max_pairs": 2, "seed": 42, "batch_size": 1,
            "watchdog_s": 60.0, "lease_ttl_s": 600.0,
            "openings_name": "book.json", "openings_sha256": SHA_A, "draw_adjudication": None,
        }
        sum_with_eff = {
            "sprt": {"pairs": 1, "games": 2, "wins": 2, "draws": 0, "losses": 0, "pentanomial": [0, 0, 0, 0, 1], "llr": 0.1, "elo": 50.0, "elo_err95": 100.0, "lower_bound": -2.94, "upper_bound": 2.94, "status": "RUNNING"},
            "prefix_pairs": 1, "prefix_frozen": False,
            "scored_pentanomial": [0, 0, 0, 0, 1], "scored_wins": 2, "scored_draws": 0, "scored_losses": 0,
            "effective_nnue_sha256": SHA_A,
        }
        sum_no_eff = {
            "sprt": {"pairs": 0, "games": 0, "wins": 0, "draws": 0, "losses": 0, "pentanomial": [0, 0, 0, 0, 0], "llr": 0.0, "elo": 0.0, "elo_err95": 0.0, "lower_bound": -2.94, "upper_bound": 2.94, "status": "RUNNING"},
            "prefix_pairs": 0, "prefix_frozen": False,
            "scored_pentanomial": [0, 0, 0, 0, 0], "scored_wins": 0, "scored_draws": 0, "scored_losses": 0,
        }
        with store_init._tx():
            store_init.conn.execute(
                "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, started_at, config_json, summary_json) "
                "VALUES ('job-eff', 'legacy-with-eff', 'sprt', 'running', 0, 1, ?, ?, ?, ?)",
                (now, now, json.dumps(cfg_unpinned), json.dumps(sum_with_eff)),
            )
            store_init.conn.execute(
                "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state) "
                "VALUES ('job-eff', 1, 0, 1, 'op_1', '[\"7,7\"]', 'pending')",
            )
            store_init.conn.execute(
                "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, config_json, summary_json) "
                "VALUES ('job-no-eff', 'legacy-unpinned', 'sprt', 'queued', 0, 1, ?, ?, ?)",
                (now, json.dumps(cfg_unpinned), json.dumps(sum_no_eff)),
            )
            store_init.conn.execute(
                "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state) "
                "VALUES ('job-no-eff', 0, 0, 0, 'op_0', '[\"7,7\"]', 'pending')",
            )
        store_init.close()

        # Re-open with upgraded ClusterStore -> migrates job-eff's nnue_sha256=SHA_A and marks job-no-eff INVALID!
        upgraded = mc.ClusterStore(legacy_db)
        try:
            d_eff = upgraded.get_job_detail("job-eff")
            self.assertEqual(d_eff["status"], "running")
            self.assertEqual(d_eff["config"]["nnue_sha256"], SHA_A)
            cl = upgraded.claim_tasks("w-eff", max_tasks=1, max_threads=1, has_nnue=True, nnue_sha256=SHA_A)
            self.assertIsNotNone(cl["job"])
            self.assertEqual(cl["job"]["job_id"], "job-eff")
            t1 = cl["tasks"][0]
            r_ok = upgraded.submit_results(
                "w-eff",
                "job-eff",
                [make_git_result(t1["task_idx"], t1["lease_epoch"], base_nnue_mode="nnue", base_nnue_sha256=SHA_A, cand_nnue_mode="nnue", cand_nnue_sha256=SHA_A)],
            )
            self.assertEqual(r_ok["accepted"], 1)

            d_no = upgraded.get_job_detail("job-no-eff")
            self.assertEqual(d_no["status"], "INVALID")
            self.assertIn("no pinned nnue_sha256", d_no["fault_reason"])
        finally:
            upgraded.close()

    def test_delete_and_prune_offline_workers_api_and_safety(self) -> None:
        now = time.time()
        # Register 4 workers: 1 online, 1 stale-idle, 1 offline-idle, 1 stale-with-active-lease
        for wid, name, age in (
            ("w-online", "epyc-live", 0.0),
            ("w-stale-idle", "epyc-stale", mc.DEFAULT_WORKER_STALE_S + 20.0),
            ("w-offline-idle", "epyc-dead", mc.DEFAULT_WORKER_STALE_S * 5 + 30.0),
            ("w-stale-leased", "epyc-leased", mc.DEFAULT_WORKER_STALE_S + 40.0),
        ):
            self.store.upsert_worker_heartbeat(
                {
                    "worker_id": wid,
                    "name": name,
                    "platform": "Linux",
                    "arch": "x86_64",
                    "isa": "AVX512VNNI",
                    "cpu_count": 64,
                    "max_threads": 32,
                    "slots": 32,
                }
            )
            if age > 0:
                with self.store._tx():
                    self.store.conn.execute(
                        "UPDATE workers SET last_seen=? WHERE worker_id=?", (now - age, wid)
                    )

        # Create a job: w-offline-idle completes pair 0 (historical contribution), w-stale-leased holds active lease on pair 1
        jid = self.store.create_sprt_job(
            {
                "name": "worker-delete-safety",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 1,
                "no_nnue": True,
                "lease_ttl_s": 600.0,
            }
        )["job_id"]
        c0 = self.store.claim_tasks("w-offline-idle", max_tasks=1, max_threads=1)
        t0 = c0["tasks"][0]
        self.store.submit_results(
            "w-offline-idle", jid, [make_git_result(t0["task_idx"], t0["lease_epoch"])]
        )
        # Re-age w-offline-idle after submit updated last_seen
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE workers SET last_seen=? WHERE worker_id=?",
                (now - (mc.DEFAULT_WORKER_STALE_S * 5 + 30.0), "w-offline-idle"),
            )
        c1 = self.store.claim_tasks("w-stale-leased", max_tasks=1, max_threads=1)
        self.assertEqual(len(c1["tasks"]), 1)

        # Overview exposes accurate deletable & leased_tasks flags
        ov = mc.http_json(self.url, "/api/overview")
        by_id = {w["worker_id"]: w for w in ov["workers"]}
        self.assertFalse(by_id["w-online"]["deletable"])
        self.assertEqual(by_id["w-online"]["leased_tasks"], 0)
        self.assertTrue(by_id["w-stale-idle"]["deletable"])
        self.assertTrue(by_id["w-offline-idle"]["deletable"])
        self.assertFalse(by_id["w-stale-leased"]["deletable"])
        self.assertEqual(by_id["w-stale-leased"]["leased_tasks"], 1)

        # Auth required for DELETE and prune
        with self.assertRaises(mc.HTTPClientError) as ctx_401:
            mc.http_json(self.url, "/api/workers/w-offline-idle", "DELETE", None, token="wrong")
        self.assertEqual(ctx_401.exception.status_code, 401)
        with self.assertRaises(mc.HTTPClientError) as ctx_401_p:
            mc.http_json(self.url, "/api/workers/prune", "POST", {}, token="wrong")
        self.assertEqual(ctx_401_p.exception.status_code, 401)

        # Active/online worker & leased stale worker MUST return 409 Conflict
        with self.assertRaises(mc.HTTPClientError) as ctx_online:
            mc.http_json(self.url, "/api/workers/w-online", "DELETE", None, token=self.token)
        self.assertEqual(ctx_online.exception.status_code, 409)
        with self.assertRaises(mc.HTTPClientError) as ctx_leased:
            mc.http_json(self.url, "/api/workers/w-stale-leased", "DELETE", None, token=self.token)
        self.assertEqual(ctx_leased.exception.status_code, 409)

        # Unknown worker returns 404 Not Found
        with self.assertRaises(mc.HTTPClientError) as ctx_404:
            mc.http_json(self.url, "/api/workers/no-such-worker", "DELETE", None, token=self.token)
        self.assertEqual(ctx_404.exception.status_code, 404)

        # Delete offline worker via DELETE; historical job worker_breakdown must remain intact!
        res_del = mc.http_json(self.url, "/api/workers/w-offline-idle", "DELETE", None, token=self.token)
        self.assertTrue(res_del["deleted"])
        self.assertEqual(res_del["worker_id"], "w-offline-idle")
        detail = self.store.get_job_detail(jid)
        self.assertEqual(len(detail["worker_breakdown"]), 1)
        self.assertEqual(detail["worker_breakdown"][0]["worker_id"], "w-offline-idle")
        self.assertEqual(detail["worker_breakdown"][0]["pairs"], 1)

        # Prune remaining idle stale/offline workers skips active-leased & online workers
        res_prune = mc.http_json(self.url, "/api/workers/prune", "POST", {}, token=self.token)
        self.assertEqual(res_prune["deleted"], 1)
        self.assertEqual(res_prune["worker_ids"], ["w-stale-idle"])
        self.assertEqual(res_prune["skipped_leased"], 1)

        # Once w-stale-leased's lease expires, POST /api/workers/<id>/delete reclaims & removes it
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at=? WHERE job_id=? AND lease_worker=?",
                (now - 5.0, jid, "w-stale-leased"),
            )
        res_post_del = mc.http_json(
            self.url, "/api/workers/w-stale-leased/delete", "POST", {}, token=self.token
        )
        self.assertTrue(res_post_del["deleted"])
        ov_after = mc.http_json(self.url, "/api/overview")
        self.assertEqual([w["worker_id"] for w in ov_after["workers"]], ["w-online"])

        # Deleted worker can cleanly re-register if it comes back online later
        self.store.upsert_worker_heartbeat({"worker_id": "w-offline-idle", "name": "epyc-reborn"})
        ov_reborn = mc.http_json(self.url, "/api/overview")
        self.assertIn("w-offline-idle", {w["worker_id"] for w in ov_reborn["workers"]})

        # Dashboard HTML reflects compact VS Code dark theme & offline worker delete controls
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn("#1e1e1e", html)
        self.assertIn("#252526", html)
        self.assertIn("data-del-worker", html)
        self.assertIn('id="btn-prune-workers"', html)
        self.assertIn("/api/workers/prune", html)
        self.assertIn("method:'DELETE'", html)

        # CLI `remove-worker` parses both --worker-id and --offline
        p = mc.build_parser()
        a_single = p.parse_args(["remove-worker", "--server", self.url, "--worker-id", "w-dead"])
        self.assertEqual(a_single.worker_id, "w-dead")
        self.assertFalse(a_single.offline)
        a_prune = p.parse_args(["remove-worker", "--server", self.url, "--offline"])
        self.assertTrue(a_prune.offline)
        self.assertIsNone(a_prune.worker_id)

    def test_anomaly_validation_worker_e2e_and_anomalies_cli(self) -> None:
        # 1. validate_task_result_record accepts legacy & valid anomaly payloads, rejects malformed ones
        base_ok = make_git_result(0, 1)
        self.assertEqual(mc.validate_task_result_record(base_ok)["pair_bin"], 4)
        valid_ev = {
            "kind": "mate_flip",
            "severity": "high",
            "game": "a",
            "side": "black",
            "ply": 19,
            "prev_ply": 17,
            "move": "5,6",
            "prev_cp": 31980,
            "cur_cp": -31995,
            "swing_cp": -63975,
        }
        with_anom = dict(base_ok, anomalies=[valid_ev], anomaly_moves_a=["7,7", "8,8", "5,6"])
        self.assertEqual(len(mc.validate_task_result_record(with_anom)["anomalies"]), 1)

        for bad_patch in (
            {"anomalies": "not-a-list"},
            {"anomalies": [valid_ev] * 9},
            {"anomalies": [dict(valid_ev, severity="critical")]},
            {"anomalies": [dict(valid_ev, game="c")]},
            {"anomalies": [dict(valid_ev, side="red")]},
            {"anomalies": [dict(valid_ev, kind="")]},
            {"anomaly_moves_a": "7,7"},
            {"anomaly_moves_a": ["7,7"] * 226},
            {"anomaly_moves_b": [123]},
        ):
            with self.subTest(bad_patch=bad_patch):
                with self.assertRaises(ValueError):
                    mc.validate_task_result_record({**base_ok, **bad_patch})

        # 2. End-to-end ClusterWorker -> Coordinator SPRT with a mate_flip on cand (Black in game a)
        dummy_bin = self.tmp_path / ("dummy_anom.exe" if sys.platform == "win32" else "dummy_anom")
        dummy_bin.write_bytes(b"mock-anom-bin")
        dummy_sha = mt.sha256_file(dummy_bin)
        my_plat = f"{platform.system()}/{platform.machine()}"

        jid = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "e2e-mate-flip-warning",
                "base_kind": "external",
                "base_ref": "base",
                "base_allowed_sha256": {my_plat: dummy_sha},
                "cand_kind": "external",
                "cand_ref": "cand",
                "cand_allowed_sha256": {my_plat: dummy_sha},
                "mode": "movetime",
                "openings": str(self.book),
                "min_pairs": 10,
                "max_pairs": 1,
                "batch_size": 1,
                "no_nnue": True,
                "no_tc_scaling": True,
            },
            token=self.token,
        )["job_id"]

        args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-anom",
                "--work-dir", str(self.tmp_path / "work_anom"),
                "--nnue", "<internal>",
                "--local-bin", f"base={dummy_bin}",
                "--local-bin", f"cand={dummy_bin}",
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.02",
                "--no-tc-scaling",
                "--max-loops", "2",
            ]
        )
        worker = mc.ClusterWorker(args)
        orig_play = mt.play_opening_pair
        flip_moves = ["7,7", "8,8", "5,6", "7,4", "7,8", "5,7"]

        def mate_flip_play(**kwargs: object) -> dict[str, object]:
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": kwargs["opening"]["id"],  # type: ignore[index]
                "opening_moves": kwargs["opening"]["moves"],  # type: ignore[index]
                "pair_bin": 1,
                "cand_wins": 0,
                "draws": 1,
                "cand_losses": 1,
                "game_cand_black": {
                    "winner": "white",
                    "end": "five",
                    "forfeit": None,
                    "plies": len(flip_moves),
                    "opening_plies": 2,
                    "moves": flip_moves,
                    "search": [
                        {"depth": 22, "score": 31980, "bound": None, "nodes": 80000, "ms": 200.0},
                        {"depth": 20, "score": 400, "bound": None, "nodes": 50000, "ms": 150.0},
                        {"depth": 199, "score": -31995, "bound": None, "nodes": 3000, "ms": 5.0},
                        {"depth": 199, "score": 31996, "bound": None, "nodes": 1000, "ms": 2.0},
                    ],
                },
                "game_cand_white": {
                    "winner": None,
                    "end": "draw_adjudicated_score",
                    "forfeit": None,
                    "plies": 50,
                    "opening_plies": 2,
                    "moves": ["7,7", "8,8"],
                    "search": [
                        {"depth": 14, "score": 10, "bound": None, "nodes": 10000, "ms": 50.0},
                        {"depth": 14, "score": -10, "bound": None, "nodes": 10000, "ms": 50.0},
                    ],
                },
            }

        mt.play_opening_pair = mate_flip_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # Job MUST stay valid (advisory warnings never invalidate a match!)
        detail = mc.http_json(self.url, f"/api/jobs/{jid}")
        self.assertEqual(detail["status"], "INCONCLUSIVE")
        self.assertEqual(detail["anomaly_summary"], {"high": 1, "warn": 0})
        self.assertEqual([w["code"] for w in detail["anomalies"]["warnings"]], ["mate_flip"])
        ev0 = detail["anomalies"]["game_events"][0]
        self.assertEqual((ev0["kind"], ev0["engine"], ev0["role"], ev0["side"]), ("mate_flip", "cand", "cand", "black"))
        self.assertEqual(ev0["moves"], flip_moves)

        # Clean game b omitted anomaly_moves_b from tasks.result_json (zero extra storage on clean games)
        raw_res = json.loads(
            self.store.conn.execute("SELECT result_json FROM tasks WHERE job_id=? AND task_idx=0", (jid,)).fetchone()["result_json"]
        )
        self.assertIn("anomaly_moves_a", raw_res)
        self.assertNotIn("anomaly_moves_b", raw_res)

        # /api/overview exposes anomaly_summary badge without scanning tasks
        ov = mc.http_json(self.url, "/api/overview")
        j_ov = next(j for j in ov["jobs"] if j["job_id"] == jid)
        self.assertEqual(j_ov["anomaly_summary"], {"high": 1, "warn": 0})

        # CLI `anomalies` works with both --server and --db (JSON and human output)
        import contextlib
        import io

        for cli_args in (
            ["anomalies", "--server", self.url, "--job-id", jid, "--json"],
            ["anomalies", "--db", str(self.store.db_path), "--job-id", jid, "--json"],
        ):
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = mc.cmd_anomalies(mc.build_parser().parse_args(cli_args))
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["job_id"], jid)
            self.assertEqual(payload["anomalies"]["high_count"], 1)

        buf_txt = io.StringIO()
        with contextlib.redirect_stdout(buf_txt):
            rc = mc.cmd_anomalies(mc.build_parser().parse_args(["anomalies", "--db", str(self.store.db_path)]))
        self.assertEqual(rc, 0)
        self.assertIn("mate_flip", buf_txt.getvalue())

    def test_cluster_retroactive_tournament_and_sprt_statistical_anomalies(self) -> None:
        # 1. Retroactive tournament warnings (no worker `anomalies` fields, purely from pair metadata)
        ops = [{"id": "op-trap", "moves": ["7,7", "8,8", "7,8", "8,7"]}] + [
            {"id": f"op-std-{i}", "moves": ["7,7", "8,8", "6,6", "9,9"]} for i in range(29)
        ]
        tour_book = self.tmp_path / "tour_anom_book.json"
        tour_book.write_text(json.dumps({"openings": ops}), encoding="utf-8")

        t_jid = self.store.create_tournament_job(
            {
                "name": "retro-tour-anom",
                "participants": [
                    {"label": "v-top1", "ref": COMMIT_A},
                    {"label": "v-top2", "ref": COMMIT_B},
                    {"label": "v-mid", "ref": COMMIT_A},
                    {"label": "v-weak", "ref": COMMIT_B},
                ],
                "pairs_per_matchup": 30,
                "mode": "movetime",
                "openings": str(tour_book),
                "batch_size": 100,
                "no_nnue": True,
            }
        )["job_id"]
        # Force 4 extra tasks on matchup involving v-top1 to use op-trap so v-top1 hits >=5 fast losses on op-trap
        t_cfg = self.store.get_job_detail(t_jid)["config"]
        m_by_id = {int(m["matchup_id"]): (int(m["p1"]), int(m["p2"])) for m in t_cfg["matchups"]}
        with self.store._tx():
            for mid, (p1, p2) in m_by_id.items():
                if p1 == 0 or p2 == 0:
                    self.store.conn.execute(
                        "UPDATE tasks SET opening_id='op-trap' WHERE job_id=? AND matchup_id=? AND pair_idx < 3",
                        (t_jid, mid),
                    )

        # Claim & submit all 180 pairs with realistic skill hierarchy (v-top1 >> v-top2 > v-mid >> v-weak)
        # EXCEPT on op-trap, v-top1 loses BOTH games in 22 plies (fast_loss_cluster + opening_fast_five + severe_upset)!
        p_commits = {0: COMMIT_A, 1: COMMIT_B, 2: COMMIT_A, 3: COMMIT_B}
        strength = {0: 3, 1: 2, 2: 1, 3: 0}
        while True:
            cl = self.store.claim_tasks("w-tour", max_tasks=60, max_threads=1)
            if not cl["job"] or cl["job"]["job_id"] != t_jid:
                break
            batch = []
            for t in cl["tasks"]:
                p1, p2 = m_by_id[int(t["matchup_id"])]
                oid = t["opening_id"]
                src_kw = {"base_commit": p_commits[p2], "cand_commit": p_commits[p1], "matchup_id": int(t["matchup_id"])}
                if oid == "op-trap" and (p1 == 0 or p2 == 0):
                    # v-top1 loses both games in 22/23 plies (even/odd parity so winner matches)
                    if p1 == 0:
                        # p1=v-top1 (cand) loses game a (black -> even 22 plies) and game b (white -> odd 23 plies)
                        rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=0, wins=0, draws=0, losses=2, **src_kw)
                        rec.update(end_a="five", plies_a=22, end_b="five", plies_b=23)
                    else:
                        # p2=v-top1 (base) loses game a (white -> odd 23 plies) and game b (black -> even 22 plies)
                        rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=4, wins=2, draws=0, losses=0, **src_kw)
                        rec.update(end_a="five", plies_a=23, end_b="five", plies_b=22)
                else:
                    if strength[p1] > strength[p2]:
                        # Strong beats weak 2-0 on normal openings (long 60-ply games)
                        rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=4, wins=2, draws=0, losses=0, **src_kw)
                        rec.update(end_a="five", plies_a=61, end_b="five", plies_b=60)
                    else:
                        rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=0, wins=0, draws=0, losses=2, **src_kw)
                        rec.update(end_a="five", plies_a=60, end_b="five", plies_b=61)
                batch.append(rec)
            self.store.submit_results("w-tour", t_jid, batch)

        td = self.store.get_job_detail(t_jid)
        self.assertEqual(td["status"], "COMPLETED")
        t_codes = {w["code"]: w for w in td["anomalies"]["warnings"]}
        self.assertIn("opening_fast_five", t_codes)
        self.assertIn("fast_loss_cluster", t_codes)
        self.assertIn("v-top1", t_codes["fast_loss_cluster"]["detail"])
        self.assertIn("severe_upset", t_codes)
        self.assertIn("v-top1 vs v-weak", t_codes["severe_upset"]["detail"])
        self.assertGreaterEqual(td["anomaly_summary"]["high"], 2)

        # 2. Retroactive SPRT warnings: color_asymmetry (se_d == 0) + worker_nps_skew + high_draw_ply_cap + DB migration backfill
        sprt_book = write_tiny_openings(self.tmp_path / "sprt_anom_book.json", 64)
        s_jid = self.store.create_sprt_job(
            {
                "name": "retro-sprt-anom",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(sprt_book),
                "min_pairs": 60,
                "max_pairs": 60,
                "batch_size": 30,
                "no_nnue": True,
                "no_tc_scaling": False,
            }
        )["job_id"]
        self.store.upsert_worker_heartbeat({"worker_id": "w-fast", "name": "epyc-fast"})
        self.store.upsert_worker_heartbeat({"worker_id": "w-slow", "name": "win-throttled"})
        for wid, avg_nps in (("w-fast", 400000), ("w-slow", 100000)):
            cl = self.store.claim_tasks(
                wid, max_tasks=30, max_threads=1, worker_capabilities=mc.WORKER_CAPABILITIES
            )
            batch = []
            for t in cl["tasks"]:
                # cand wins every Black game (a: odd 55 plies) & loses every White game (b: odd 55 plies)
                # except 10 games where game b ends in draw_adjudicated_ply (>10% total games)
                if t["task_idx"] < 14:
                    rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=3, wins=1, draws=1, losses=0)
                    rec.update(end_a="five", plies_a=55, end_b="draw_adjudicated_ply", plies_b=180)
                else:
                    rec = make_git_result(t["task_idx"], t["lease_epoch"], pair_bin=2, wins=1, draws=0, losses=1)
                    rec.update(end_a="five", plies_a=55, end_b="five", plies_b=55)
                rec.update(
                    worker_id=wid,
                    reference_nps=mt.REFERENCE_NPS["classical"],
                    tc_scale=0.5,
                    avg_nps_a=avg_nps,
                    avg_nps_b=avg_nps,
                )
                batch.append(rec)
            self.store.submit_results(wid, s_jid, batch)

        sd = self.store.get_job_detail(s_jid)
        s_codes = {w["code"]: w for w in sd["anomalies"]["warnings"]}
        self.assertIn("color_asymmetry", s_codes)
        self.assertIn("high_draw_ply_cap", s_codes)
        self.assertIn("worker_nps_skew", s_codes)
        self.assertIn("4.00x", s_codes["worker_nps_skew"]["detail"])

        # 3. Pre-upgrade DB migration backfills `anomaly_summary` in jobs.summary_json for /api/overview
        import shutil as _shutil

        with self.store._lock:
            self.store.conn.execute("PRAGMA wal_checkpoint(TRUNCATE)")
        mig_db = self.tmp_path / "mig_anom.db"
        _shutil.copyfile(self.store.db_path, mig_db)
        raw_conn = sqlite3.connect(str(mig_db))
        try:
            for (jid_m,) in ((t_jid,), (s_jid,)):
                sm = json.loads(raw_conn.execute("SELECT summary_json FROM jobs WHERE job_id=?", (jid_m,)).fetchone()[0])
                sm.pop("anomaly_summary", None)
                raw_conn.execute("UPDATE jobs SET summary_json=? WHERE job_id=?", (json.dumps(sm), jid_m))
            raw_conn.commit()
        finally:
            raw_conn.close()

        upgraded = mc.ClusterStore(mig_db)
        try:
            ov_up = {j["job_id"]: j for j in upgraded.get_overview()["jobs"]}
            self.assertGreaterEqual(ov_up[t_jid]["anomaly_summary"]["high"], 2)
            self.assertGreaterEqual(ov_up[s_jid]["anomaly_summary"]["warn"], 3)
        finally:
            upgraded.close()

        # 3b. Pre-upgrade DB with an unversioned stale `anomaly_summary` (e.g. master cached a 23-ply
        #     deep VCT blunder as high=1, warn=0) must be refreshed once on startup so /api/overview
        #     matches get_job_detail() (high=0, warn=1), and skipped on subsequent restarts.
        stale_db = self.tmp_path / "stale_anom_ver.db"
        stale_store = mc.ClusterStore(stale_db)
        try:
            st_job = stale_store.create_sprt_job(
                {
                    "job_id": "sprt-stale-ver",
                    "name": "stale-summary-upgrade",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 1,
                    "no_nnue": True,
                }
            )
            st_jid = st_job["job_id"]
            stale_store.upsert_worker_heartbeat({"worker_id": "w-stale", "name": "stale-w", "slots": 1})
            cl_st = stale_store.claim_tasks("w-stale", max_tasks=1, max_threads=1)
            t0 = cl_st["tasks"][0]
            rec_st = make_git_result(t0["task_idx"], t0["lease_epoch"], pair_bin=2, wins=1, draws=0, losses=1)
            rec_st.update(
                plies_a=42,
                plies_b=40,
                end_a="five",
                end_b="five",
                anomalies=[
                    {
                        "kind": "blunder_to_mate",
                        "severity": "high",
                        "game": "a",
                        "side": "black",
                        "ply": 19,
                        "prev_ply": 17,
                        "prev_cp": 745,
                        "cur_cp": -31977,
                        "prev_depth": 23,
                        "cur_depth": 43,
                    }
                ],
            )
            stale_store.submit_results("w-stale", st_jid, [rec_st])
            # Simulate pre-upgrade master DB state: cached {"high": 1, "warn": 0} without anomaly_summary_version.
            with stale_store._tx():
                sm_raw = json.loads(
                    stale_store.conn.execute("SELECT summary_json FROM jobs WHERE job_id=?", (st_jid,)).fetchone()[0]
                )
                sm_raw["anomaly_summary"] = {"high": 1, "warn": 0}
                sm_raw.pop("anomaly_summary_version", None)
                stale_store.conn.execute(
                    "UPDATE jobs SET summary_json=? WHERE job_id=?",
                    (json.dumps(sm_raw), st_jid),
                )
        finally:
            stale_store.close()

        # First startup after upgrade refreshes stale cache once and persists ANOMALY_SUMMARY_VERSION.
        reopened1 = mc.ClusterStore(stale_db)
        try:
            ov1 = {j["job_id"]: j for j in reopened1.get_overview()["jobs"]}
            det1 = reopened1.get_job_detail(st_jid)
            self.assertEqual(ov1[st_jid]["anomaly_summary"], {"high": 0, "warn": 1})
            self.assertEqual(det1["anomaly_summary"], {"high": 0, "warn": 1})
            persisted = json.loads(
                reopened1.conn.execute("SELECT summary_json FROM jobs WHERE job_id=?", (st_jid,)).fetchone()[0]
            )
            self.assertEqual(persisted.get("anomaly_summary_version"), mc.ANOMALY_SUMMARY_VERSION)
        finally:
            reopened1.close()

        # Second startup skips already-versioned jobs without re-running analyze_cluster_job_anomalies.
        orig_analyze = mc.analyze_cluster_job_anomalies
        analyze_calls = 0

        def _counting_analyze(*args: object, **kwargs: object) -> dict[str, object]:
            nonlocal analyze_calls
            analyze_calls += 1
            return orig_analyze(*args, **kwargs)  # type: ignore[arg-type]

        mc.analyze_cluster_job_anomalies = _counting_analyze  # type: ignore[assignment]
        try:
            reopened2 = mc.ClusterStore(stale_db)
            try:
                self.assertEqual(analyze_calls, 0)
                ov2 = {j["job_id"]: j for j in reopened2.get_overview()["jobs"]}
                self.assertEqual(ov2[st_jid]["anomaly_summary"], {"high": 0, "warn": 1})
            finally:
                reopened2.close()
        finally:
            mc.analyze_cluster_job_anomalies = orig_analyze  # type: ignore[assignment]

        # 4. Tournament asymmetric_blunders: tied 2-engine or multi-engine counts must NOT false-positive,
        #    while true single-engine concentration (including 2-player 4 vs 0 and 4-player 5 vs 1) MUST trigger.
        def _mk_tour_anom_rows(counts_by_label: dict[str, int], labels: list[str]) -> dict[str, object]:
            cfg_t = {
                "participants": [{"label": lb} for lb in labels],
                "matchups": [{"matchup_id": i, "p1": i, "p2": (i + 1) % len(labels)} for i in range(len(labels))],
                "mode": "movetime",
            }
            rows_t = []
            tidx = 0
            for i, lb in enumerate(labels):
                for _ in range(counts_by_label.get(lb, 0)):
                    rows_t.append(
                        {
                            "task_idx": tidx,
                            "matchup_id": i,
                            "pair_idx": tidx,
                            "opening_id": f"op-{tidx}",
                            "opening_moves_json": "[]",
                            "result_json": {
                                "anomalies": [
                                    {"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "ply": 20}
                                ]
                            },
                        }
                    )
                    tidx += 1
            return mc.analyze_cluster_job_anomalies("tournament", cfg_t, {}, rows_t)

        # Tied counts -> no asymmetric_blunders
        for lbls, cnts in (
            (["A", "B"], {"A": 4, "B": 4}),
            (["A", "B", "C", "D"], {"A": 5, "B": 5}),
            (["A", "B", "C", "D"], {"A": 5, "B": 3}),
        ):
            res_t = _mk_tour_anom_rows(cnts, lbls)
            self.assertNotIn("asymmetric_blunders", {w["code"] for w in res_t["warnings"]}, (lbls, cnts))

        # True single-engine concentration -> triggers asymmetric_blunders on A
        for lbls, cnts in (
            (["A", "B"], {"A": 4, "B": 0}),
            (["A", "B", "C", "D"], {"A": 5, "B": 1}),
        ):
            res_t = _mk_tour_anom_rows(cnts, lbls)
            self.assertIn("asymmetric_blunders", {w["code"] for w in res_t["warnings"]}, (lbls, cnts))

        # 4b. Coordinator filters unreachable draw_adjudicated_ply phantom_win and depth=1 forced-move blunders
        noisy_rows = [
            {
                "task_idx": 0,
                "matchup_id": 0,
                "pair_idx": 0,
                "opening_id": "op-cap",
                "opening_moves_json": "[]",
                "result_json": {
                    "anomalies": [
                        {
                            "kind": "phantom_win",
                            "severity": "high",
                            "game": "b",
                            "side": "black",
                            "ply": 140,
                            "prev_ply": 139,
                            "prev_cp": 31996,
                            "end": "draw_adjudicated_ply",
                        },
                        {
                            "kind": "blunder_to_mate",
                            "severity": "high",
                            "game": "b",
                            "side": "black",
                            "ply": 37,
                            "prev_ply": 35,
                            "prev_cp": 317,
                            "cur_cp": -31989,
                            "prev_depth": 1,
                            "cur_depth": 199,
                        },
                    ]
                },
            }
        ]
        filtered = mc.analyze_cluster_job_anomalies("sprt", {"base_ref": "base", "cand_ref": "cand"}, {}, noisy_rows)
        self.assertEqual((filtered["high_count"], filtered["warn_count"], filtered["game_events"]), (0, 0, []))

        # 4c. Coordinator retro-reclassifies stored blunder_to_mate rows by effective mate distance:
        #     - short mate (<= 12 eff plies) stays high blunder_to_mate
        #     - deep VCT (> 12 eff plies, prev_cp >= 150 or eff <= 16) downgrades to warn deep_blunder_to_mate
        #     - cross-turn equal-position mate exceeding 16 eff plies after skipped forced moves is dropped
        legacy_blunder_rows = [
            {
                "task_idx": 0,
                "matchup_id": 0,
                "pair_idx": 495,
                "opening_id": "op-short",
                "opening_moves_json": "[]",
                "result_json": {
                    "anomalies": [
                        {
                            "kind": "blunder_to_mate",
                            "severity": "high",
                            "game": "a",
                            "side": "black",
                            "ply": 63,
                            "prev_ply": 61,
                            "prev_cp": 9,
                            "cur_cp": -31989,
                            "prev_depth": 31,
                            "cur_depth": 41,
                        },
                    ]
                },
            },
            {
                "task_idx": 1,
                "matchup_id": 0,
                "pair_idx": 46,
                "opening_id": "op-deep-vct",
                "opening_moves_json": "[]",
                "result_json": {
                    "anomalies": [
                        {
                            "kind": "blunder_to_mate",
                            "severity": "high",
                            "game": "a",
                            "side": "black",
                            "ply": 19,
                            "prev_ply": 17,
                            "prev_cp": 745,
                            "cur_cp": -31977,
                            "prev_depth": 23,
                            "cur_depth": 43,
                        },
                    ]
                },
            },
            {
                "task_idx": 2,
                "matchup_id": 0,
                "pair_idx": 211,
                "opening_id": "op-skipped-forced",
                "opening_moves_json": "[]",
                "result_json": {
                    "anomalies": [
                        {
                            "kind": "blunder_to_mate",
                            "severity": "high",
                            "game": "b",
                            "side": "black",
                            "ply": 69,
                            "prev_ply": 65,
                            "prev_cp": 11,
                            "cur_cp": -31987,
                            "prev_depth": 32,
                            "cur_depth": 43,
                        },
                        {
                            "kind": "blunder_to_mate",
                            "severity": "high",
                            "game": "b",
                            "side": "white",
                            "ply": 71,
                            "prev_ply": 65,
                            "prev_cp": 11,
                            "cur_cp": -31987,
                            "prev_depth": 32,
                            "cur_depth": 43,
                        },
                    ]
                },
            },
        ]
        reclassified = mc.analyze_cluster_job_anomalies(
            "sprt", {"base_ref": "base", "cand_ref": "cand"}, {}, legacy_blunder_rows
        )
        self.assertEqual((reclassified["high_count"], reclassified["warn_count"]), (1, 1))
        self.assertEqual(
            [(w["code"], w["severity"], w["count"]) for w in reclassified["warnings"]],
            [("blunder_to_mate", "high", 1), ("deep_blunder_to_mate", "warn", 2)],
        )
        self.assertEqual(
            [(e["pair_idx"], e["kind"], e["severity"]) for e in reclassified["game_events"]],
            [
                (495, "blunder_to_mate", "high"),
                (46, "deep_blunder_to_mate", "warn"),
                (211, "deep_blunder_to_mate", "warn"),
            ],
        )

        # 4d. Coordinator retro-filters legacy unscaled low_clock warnings on scaled STC jobs,
        #     preserves unrounded boundary events (66.08 < 66.1), and keeps LTC near-forfeit alerts (277.6 < 331.9).
        stc_lc_cfg = {"base_ref": "base", "cand_ref": "cand", "mode": "clock", "tc": "10+0.1"}
        stc_lc_rows = [
            {
                "task_idx": i,
                "matchup_id": 0,
                "pair_idx": i,
                "opening_id": f"op-stc-{i}",
                "opening_moves_json": "[]",
                "result_json": {
                    "tc_scale": 0.461,
                    "anomalies": [
                        {"kind": "low_clock", "severity": "warn", "game": "a", "side": "black", "ply": 90, "clock_ms": 75.3},
                        {"kind": "low_clock", "severity": "warn", "game": "b", "side": "white", "ply": 92, "clock_ms": 66.08},
                    ],
                },
            }
            for i in range(3)
        ]
        stc_lc_res = mc.analyze_cluster_job_anomalies("sprt", stc_lc_cfg, {}, stc_lc_rows)
        self.assertEqual(stc_lc_res["kind_counts"].get("low_clock"), 3)
        self.assertEqual(len(stc_lc_res["game_events"]), 3)
        self.assertTrue(all(e["clock_ms"] == 66.08 for e in stc_lc_res["game_events"]))
        stc_lc_warn = {w["code"]: w for w in stc_lc_res["warnings"]}["low_clock"]
        self.assertIn("66.1 ms", stc_lc_warn["detail"])

        # LTC near-forfeit (1 ms pre-inc -> 277.6 ms post-inc under 60+0.6 * 0.461, threshold 331.9 ms) is kept.
        ltc_lc_cfg = {"base_ref": "base", "cand_ref": "cand", "mode": "clock", "tc": "60+0.6"}
        ltc_lc_rows = [
            {
                "task_idx": i,
                "matchup_id": 0,
                "pair_idx": i,
                "opening_id": f"op-ltc-{i}",
                "opening_moves_json": "[]",
                "result_json": {
                    "tc_scale": 0.461,
                    "anomalies": [
                        {"kind": "low_clock", "severity": "warn", "game": "a", "side": "black", "ply": 100, "clock_ms": 277.6},
                        {"kind": "low_clock", "severity": "warn", "game": "b", "side": "white", "ply": 102, "clock_ms": 360.0},
                    ],
                },
            }
            for i in range(3)
        ]
        ltc_lc_res = mc.analyze_cluster_job_anomalies("sprt", ltc_lc_cfg, {}, ltc_lc_rows)
        self.assertEqual(ltc_lc_res["kind_counts"].get("low_clock"), 3)
        self.assertTrue(all(e["clock_ms"] == 277.6 for e in ltc_lc_res["game_events"]))
        self.assertIn("331.9 ms", {w["code"]: w for w in ltc_lc_res["warnings"]}["low_clock"]["detail"])

        # All-healthy STC rows (75.3 ms..198.8 ms) produce zero low_clock warnings.
        stc_healthy_rows = [
            {
                "task_idx": i,
                "matchup_id": 0,
                "pair_idx": i,
                "opening_id": f"op-stc-ok-{i}",
                "opening_moves_json": "[]",
                "result_json": {
                    "tc_scale": 0.461,
                    "anomalies": [
                        {"kind": "low_clock", "severity": "warn", "game": "a", "side": "black", "ply": 90, "clock_ms": 75.3 + i * 20.0},
                    ],
                },
            }
            for i in range(4)
        ]
        stc_ok_res = mc.analyze_cluster_job_anomalies("sprt", stc_lc_cfg, {}, stc_healthy_rows)
        self.assertEqual((stc_ok_res["high_count"], stc_ok_res["warn_count"], stc_ok_res["game_events"]), (0, 0, []))

        # 5. Dashboard HTML contains anomaly warning UI & UCI copy button
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn('id="job-warnings-card"', html)
        self.assertIn("renderJobWarnings", html)
        self.assertIn("anom-high", html)
        self.assertIn("data-copy-uci", html)

    def test_draw_grace_worker_capability_gating(self) -> None:
        # Grace-enabled job requires workers advertising the "draw_grace" capability
        # so unpatched pre-upgrade workers cannot silently hard-cap at max_ply=140.
        grace_job = self.store.create_sprt_job(
            {
                "job_id": "sprt-grace-cap",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
                "draw_adjudication": dict(mt.DEFAULT_DRAW_ADJUDICATION),
            }
        )
        # Pre-upgrade HTTP worker (omits "capabilities") must NOT claim the grace-enabled job.
        legacy_claim = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": "w-legacy", "max_tasks": 1, "max_threads": 1},
            token=self.token,
        )
        self.assertIsNone(legacy_claim["job"])

        # Upgraded HTTP worker advertising WORKER_CAPABILITIES CAN claim the grace-enabled job.
        upgraded_claim = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {
                "worker_id": "w-upgraded",
                "max_tasks": 1,
                "max_threads": 1,
                "capabilities": list(mc.WORKER_CAPABILITIES),
            },
            token=self.token,
        )
        self.assertIsNotNone(upgraded_claim["job"])
        self.assertEqual(upgraded_claim["job"]["job_id"], grace_job["job_id"])

        # Legacy-compatible job (grace disabled via grace_max_ply == max_ply) remains claimable
        # by unpatched workers during a mixed rolling upgrade.
        legacy_job = self.store.create_sprt_job(
            {
                "job_id": "sprt-legacy-cap",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
                "draw_adjudication": {
                    **mt.DEFAULT_DRAW_ADJUDICATION,
                    "grace_max_ply": mt.DEFAULT_DRAW_ADJUDICATION["max_ply"],
                },
            }
        )
        legacy_ok = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": "w-legacy", "max_tasks": 1, "max_threads": 1},
            token=self.token,
        )
        self.assertIsNotNone(legacy_ok["job"])
        self.assertEqual(legacy_ok["job"]["job_id"], legacy_job["job_id"])

    def test_standard_rule_sprt_tournament_capability_gating_and_multi_nnue(self) -> None:
        # 1. Unsupported rule is rejected with HTTP 400 on both SPRT and tournament creation.
        for kind, extra in (
            ("sprt", {"base_ref": COMMIT_A, "cand_ref": COMMIT_B}),
            (
                "tournament",
                {"participants": [{"label": "a", "ref": COMMIT_A}, {"label": "b", "ref": COMMIT_B}], "pairs_per_matchup": 1},
            ),
        ):
            with self.assertRaises(mc.HTTPClientError) as cm:
                mc.http_json(
                    self.url,
                    "/api/jobs",
                    "POST",
                    {
                        "kind": kind,
                        "rule": "caro",
                        "mode": "movetime",
                        "openings": str(self.book),
                        "max_pairs": 2,
                        "no_nnue": True,
                        **extra,
                    },
                    token=self.token,
                )
            self.assertEqual(cm.exception.status_code, 400)

        # 2. Standard opening book with a 6-stone overline is legal under Standard, rejected under Freestyle.
        std_book = self.tmp_path / "std_overline_book.json"
        std_book.write_text(
            json.dumps(
                {
                    "rule": "standard",
                    "openings": [
                        {
                            "id": "std-ov-0",
                            "moves": [
                                "2,7", "5,3", "3,7", "5,4", "4,7", "5,5",
                                "6,7", "5,6", "7,7", "0,1", "5,7", "0,3",
                            ],
                        },
                        {"id": "std-ov-1", "moves": ["7,7", "8,8", "6,7"]},
                    ],
                }
            ),
            encoding="utf-8",
        )
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "rule": "freestyle",
                    "mode": "movetime",
                    "openings": str(std_book),
                    "max_pairs": 1,
                    "no_nnue": True,
                }
            )

        # 3. Create Standard SPRT + Standard tournament + Freestyle NNUE SPRT jobs.
        w_dir = self.tmp_path / "multi_weights"
        w_dir.mkdir()
        w_free = w_dir / "mix9_freestyle.bin.lz4"
        w_std = w_dir / "mix9_standard.bin.lz4"
        w_free.write_bytes(b"freestyle-nnue-bytes")
        w_std.write_bytes(b"standard-nnue-bytes")
        sha_free = mt.sha256_file(w_free).lower()
        sha_std = mt.sha256_file(w_std).lower()

        std_sprt = self.store.create_sprt_job(
            {
                "job_id": "sprt-std-nnue",
                "name": "Standard NNUE SPRT",
                "rule": "standard",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(std_book),
                "max_pairs": 1,
                "min_pairs": 1,
                "no_nnue": False,
                "nnue_sha256": sha_std,
                "no_draw_adjudication": True,
            }
        )
        self.assertEqual(std_sprt["rule"], "standard")

        std_tour = self.store.create_tournament_job(
            {
                "job_id": "tour-std-cls",
                "name": "Standard Tour",
                "rule": "standard",
                "participants": [{"label": "A", "ref": COMMIT_A}, {"label": "B", "ref": COMMIT_B}],
                "pairs_per_matchup": 1,
                "mode": "movetime",
                "openings": str(std_book),
                "no_nnue": True,
                "no_draw_adjudication": True,
            }
        )
        self.assertEqual(std_tour["rule"], "standard")

        # Overview & detail expose rule='standard'.
        ov = self.store.get_overview()
        by_id = {j["job_id"]: j for j in ov["jobs"]}
        self.assertEqual(by_id["sprt-std-nnue"]["rule"], "standard")
        self.assertEqual(by_id["tour-std-cls"]["rule"], "standard")
        self.assertEqual(self.store.get_job_detail("sprt-std-nnue")["rule"], "standard")

        # 4. Pre-upgrade HTTP worker (omits capabilities OR only sends ["draw_grace"]) MUST NOT claim Standard jobs!
        for caps in (None, ["draw_grace"]):
            payload: dict[str, object] = {
                "worker_id": "w-old",
                "max_tasks": 1,
                "max_threads": 1,
                "has_nnue": True,
                "nnue_sha256": sha_std,
            }
            if caps is not None:
                payload["capabilities"] = caps
            claim = mc.http_json(self.url, "/api/tasks/claim", "POST", payload, token=self.token)
            self.assertIsNone(claim["job"], f"old worker with caps={caps} should not claim Standard job")

        # 5. submit_results fails closed if a Standard job result omits rule or reports rule='freestyle'.
        cl_chk = self.store.claim_tasks(
            "w-rule-chk",
            max_tasks=1,
            max_threads=1,
            has_nnue=True,
            nnue_sha256s=[sha_free, sha_std],
            worker_capabilities=list(mc.WORKER_CAPABILITIES),
        )
        self.assertEqual(cl_chk["job"]["job_id"], "sprt-std-nnue")
        t_chk = cl_chk["tasks"][0]
        for bad_rule in (None, "freestyle", "renju", "caro"):
            rec = make_git_result(
                t_chk["task_idx"],
                t_chk["lease_epoch"],
                base_nnue_mode="nnue",
                base_nnue_sha256=sha_std,
                cand_nnue_mode="nnue",
                cand_nnue_sha256=sha_std,
            )
            if bad_rule is not None:
                rec["rule"] = bad_rule
            with self.assertRaises(ValueError):
                self.store.submit_results("w-rule-chk", "sprt-std-nnue", [rec])
        self.store.release_tasks("w-rule-chk", "sprt-std-nnue", [[t_chk["task_idx"], t_chk["lease_epoch"]]])

        # 6. Queue a Freestyle NNUE job too; a single multi-weight worker (--nnue-dir) completes BOTH
        #    Freestyle NNUE, Standard NNUE (clock), and Standard Classical tournament without restart!
        free_sprt = self.store.create_sprt_job(
            {
                "job_id": "sprt-free-nnue",
                "name": "Freestyle NNUE SPRT",
                "rule": "freestyle",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(self.book),
                "max_pairs": 1,
                "min_pairs": 1,
                "no_nnue": False,
                "nnue_sha256": sha_free,
                "no_draw_adjudication": True,
            }
        )
        self.assertEqual(free_sprt["rule"], "freestyle")

        fake_bin = self.tmp_path / "fake_engine_multi"
        fake_bin.write_bytes(b"fake-engine-binary")
        fake_bin_sha = mt.sha256_file(fake_bin)

        w_args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--worker-id", "w-multi-rule",
                "--repo", str(mc.REPO_ROOT),
                "--work-dir", str(self.tmp_path / "work_multi_rule"),
                "--nnue-dir", str(w_dir),
                "--max-threads", "1",
                "--slots", "1",
                "--poll", "0.05",
                "--max-loops", "5",
            ]
        )
        worker = mc.ClusterWorker(w_args)
        self.assertEqual(set(worker.nnue_by_sha.keys()), {sha_free, sha_std})

        seen_probes: list[tuple[Path | None, str]] = []
        seen_plays: list[tuple[str, list[str], dict[str, object], dict[str, object]]] = []

        def fake_resolve(ref, commit=None, label="", *, engine_kind="git", allowed_sha256=None):
            return fake_bin, fake_bin_sha, f"git:{commit}"

        def spy_probe(bin_path: Path, nnue_path: Path | None, concurrency: int = 1, depth: int = 16, rule: str = "freestyle"):
            seen_probes.append((nnue_path.resolve() if nnue_path else None, rule))
            return {"median_nps": 300000, "nnue_info": "yes (AVX2/FMA)"}

        def spy_play(*, pair_idx, opening, base_bin, cand_bin, base_opts, cand_opts, rule="freestyle", **kwargs):
            seen_plays.append((rule, list(base_opts.keys()), dict(base_opts), dict(cand_opts)))
            g_win = {
                "winner": "black",
                "end": "five",
                "forfeit": None,
                "plies": 15,
                "opening_plies": len(opening["moves"]),
                "moves": list(opening["moves"]) + ["0,0"],
                "search": [{"depth": 10, "nodes": 500, "ms": 2.0, "score": 10, "bound": None, "pv": ["0,0"]}],
            }
            return {
                "pair_idx": pair_idx,
                "opening_id": opening["id"],
                "opening_moves": opening["moves"],
                "pair_bin": 2,
                "cand_wins": 1,
                "draws": 0,
                "cand_losses": 1,
                "game_cand_black": g_win,
                "game_cand_white": g_win,
            }

        orig_probe = mt.measure_concurrent_nps
        orig_play = mt.play_opening_pair
        mt.measure_concurrent_nps = spy_probe  # type: ignore[assignment]
        mt.play_opening_pair = spy_play  # type: ignore[assignment]
        worker.engine_mgr.resolve = fake_resolve  # type: ignore[method-assign]
        try:
            worker.run()
        finally:
            mt.measure_concurrent_nps = orig_probe  # type: ignore[assignment]
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # All 3 jobs completed cleanly by the same worker!
        self.assertEqual(self.store.get_job_detail("sprt-std-nnue")["status"], "INCONCLUSIVE")
        self.assertEqual(self.store.get_job_detail("tour-std-cls")["status"], "COMPLETED")
        self.assertEqual(self.store.get_job_detail("sprt-free-nnue")["status"], "INCONCLUSIVE")

        # Verify NPS probes used separate cache keys & passed rule="standard" for Standard clock job.
        probe_rules = {r for _, r in seen_probes}
        self.assertEqual(probe_rules, {"freestyle", "standard"})
        self.assertEqual(len(worker._nps_cache), 2)

        # Verify option ordering: Standard sets Rule BEFORE NNUEFile; Freestyle omits Rule for pre-PR#115 compat.
        std_plays = [p for p in seen_plays if p[0] == "standard"]
        free_plays = [p for p in seen_plays if p[0] == "freestyle"]
        self.assertEqual(len(std_plays), 2)
        self.assertEqual(len(free_plays), 1)
        for _, keys, b_opts, c_opts in std_plays:
            self.assertEqual(b_opts.get("Rule"), "standard")
            self.assertEqual(c_opts.get("Rule"), "standard")
            self.assertLess(keys.index("Rule"), keys.index("NNUEFile"))
        for _, _, b_opts, c_opts in free_plays:
            self.assertNotIn("Rule", b_opts)
            self.assertNotIn("Rule", c_opts)

        # 7. Empty --nnue-dir must fail fast instead of silently falling back to classical.
        empty_w_dir = self.tmp_path / "empty_weights_dir"
        empty_w_dir.mkdir()
        empty_args = mc.build_parser().parse_args(
            [
                "worker",
                "--server", self.url,
                "--token", self.token,
                "--repo", str(mc.REPO_ROOT),
                "--work-dir", str(self.tmp_path / "work_empty_dir"),
                "--nnue-dir", str(empty_w_dir),
            ]
        )
        with self.assertRaises(FileNotFoundError):
            mc.ClusterWorker(empty_args)

        # 8. Dashboard HTML exposes rule pill, XSS escaping, coordinate validation, and explicit Rule prefix.
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn("pill rule-std", html)
        self.assertIn("setoption name Rule value", html)
        self.assertIn("esc(e.task_idx", html)
        self.assertIn("esc(e.prev_ply", html)
        self.assertIn("coordRe", html)

    def test_standard_cluster_hardening_upgrade_caps_cache_injection_and_anomalies(self) -> None:
        # 1. Test Gap 3: Untagged opening book with a 6-stone overline is accepted by Standard
        #    and rejected by Freestyle PURELY because of the overline (no rule tag mismatch).
        untagged_ov = self.tmp_path / "untagged_overline.json"
        untagged_ov.write_text(
            json.dumps(
                {
                    "openings": [
                        {
                            "id": "ov-only",
                            "moves": [
                                "2,7", "5,3", "3,7", "5,4", "4,7", "5,5",
                                "6,7", "5,6", "7,7", "0,1", "5,7", "0,3",
                            ],
                        }
                    ]
                }
            ),
            encoding="utf-8",
        )
        with self.assertRaisesRegex(ValueError, "terminal opening"):
            self.store.create_sprt_job(
                {
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "rule": "freestyle",
                    "mode": "movetime",
                    "openings": str(untagged_ov),
                    "max_pairs": 1,
                    "no_nnue": True,
                }
            )
        std_job = self.store.create_sprt_job(
            {
                "job_id": "sprt-untagged-ov",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "rule": "standard",
                "mode": "movetime",
                "openings": str(untagged_ov),
                "max_pairs": 1,
                "no_nnue": True,
            }
        )
        self.assertEqual(std_job["rule"], "standard")

        # 2. P3-3: Direct ClusterStore.claim_tasks(..., worker_capabilities=None) MUST NOT claim Standard jobs!
        direct_none = self.store.claim_tasks("w-direct-none", max_tasks=1, max_threads=1, worker_capabilities=None)
        self.assertIsNone(direct_none["job"])
        direct_ok = self.store.claim_tasks(
            "w-direct-ok", max_tasks=1, max_threads=1, worker_capabilities=["standard_rule"]
        )
        self.assertIsNotNone(direct_ok["job"])
        self.assertEqual(direct_ok["job"]["job_id"], "sprt-untagged-ov")
        self.store.cancel_job("sprt-untagged-ov")

        # 3. P1-3: Coordinator /api/health advertises protocol_version >= 2 and 'standard_rule' capability;
        #    CLI submit-sprt / submit-tournament --rule standard MUST fail BEFORE POSTing against an old Coordinator!
        health = mc.http_json(self.url, "/api/health", "GET")
        self.assertTrue(health["ok"])
        self.assertGreaterEqual(health["protocol_version"], mc.COORDINATOR_PROTOCOL_VERSION)
        self.assertIn("standard_rule", health["capabilities"])

        post_calls: list[str] = []
        orig_http = mc.http_json

        def legacy_coord_http(server, path, method="GET", payload=None, token=None, timeout=30.0):
            if path == "/api/health":
                return {"ok": True, "time": "2026-12-01 00:00:00 UTC"}
            if method == "POST":
                post_calls.append(path)
            return orig_http(server, path, method, payload, token, timeout)

        mc.http_json = legacy_coord_http  # type: ignore[assignment]
        try:
            sprt_std_cli = mc.build_parser().parse_args(
                [
                    "submit-sprt", "--server", self.url, "--token", self.token,
                    "--repo", str(mc.REPO_ROOT), "--rule", "standard", "--no-nnue",
                    "--base-ref", COMMIT_A, "--cand-ref", COMMIT_B,
                    "--openings", str(untagged_ov), "--mode", "movetime", "--max-pairs", "1",
                ]
            )
            with self.assertRaisesRegex(RuntimeError, "standard_rule"):
                mc.cmd_submit_sprt(sprt_std_cli)

            tour_std_cli = mc.build_parser().parse_args(
                [
                    "submit-tournament", "--server", self.url, "--token", self.token,
                    "--repo", str(mc.REPO_ROOT), "--rule", "standard", "--no-nnue",
                    "--participant", f"A|{COMMIT_A}", "--participant", f"B|{COMMIT_B}",
                    "--openings", str(untagged_ov), "--mode", "movetime", "--pairs-per-matchup", "1",
                ]
            )
            with self.assertRaisesRegex(RuntimeError, "standard_rule"):
                mc.cmd_submit_tournament(tour_std_cli)
            self.assertEqual(post_calls, [], "must abort before POSTing /api/jobs to legacy Coordinator")
        finally:
            mc.http_json = orig_http  # type: ignore[assignment]

        with self.assertRaisesRegex(RuntimeError, "did not confirm rule='standard'"):
            mc.verify_job_creation_rule({"job_id": "j1", "kind": "sprt"}, "standard")

        # 4. P1-5: Control-character / newline UCI injection is rejected in CLI & store job creation.
        for bad_opt in ("RazorBase=100\nsetoption name Rule value freestyle", "RazorBase=100\r\nquit", "RazorBase=1\x00"):
            with self.assertRaises(ValueError):
                mc.parse_kv_pairs([bad_opt])
        with self.assertRaises(ValueError):
            self.store.create_sprt_job(
                {
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "rule": "standard",
                    "mode": "movetime",
                    "openings": str(untagged_ov),
                    "max_pairs": 1,
                    "no_nnue": True,
                    "cand_opts": {"RazorBase": "100\nsetoption name Rule value freestyle"},
                }
            )

        # 5. Test Gap 4: _nps_cache separates freestyle vs standard for IDENTICAL binary AND IDENTICAL classical mode!
        w_args = mc.build_parser().parse_args(
            [
                "worker", "--server", self.url, "--token", self.token,
                "--repo", str(mc.REPO_ROOT), "--work-dir", str(self.tmp_path / "work_nps_rule_sep"),
                "--max-threads", "1", "--slots", "1",
            ]
        )
        w = mc.ClusterWorker(w_args)
        probe_calls: list[str] = []
        orig_probe = mt.measure_concurrent_nps

        def fake_rule_probe(bin_path, nnue_path, concurrency=1, depth=16, rule="freestyle"):
            probe_calls.append(rule)
            return {"median_nps": 111000 if rule == "freestyle" else 222000, "nnue_info": "no (AVX2/FMA)"}

        mt.measure_concurrent_nps = fake_rule_probe  # type: ignore[assignment]
        try:
            nps_free = w._probe_worker_nps(Path("dummy"), SHA_A, use_nnue=False, load_concurrency=1, rule="freestyle")
            nps_std = w._probe_worker_nps(Path("dummy"), SHA_A, use_nnue=False, load_concurrency=1, rule="standard")
            nps_std_cached = w._probe_worker_nps(Path("dummy"), SHA_A, use_nnue=False, load_concurrency=1, rule="standard")
        finally:
            mt.measure_concurrent_nps = orig_probe  # type: ignore[assignment]
        self.assertEqual(probe_calls, ["freestyle", "standard"])
        self.assertEqual((nps_free, nps_std, nps_std_cached), (111000, 222000, 222000))
        self.assertEqual(len(w._nps_cache), 2)

        # 6. P2-4 & R2-P1-7 & T-R2-3: WorkerEngineManager persists .meta.json build attestation,
        #    detects mutation on 2nd resolve (quarantining file), rebuilds cleanly on 3rd resolve (never re-trusting
        #    tampered bytes), and detects offline tampering on worker restart (cold cache).
        mgr = mc.WorkerEngineManager(
            repo_dir=mc.REPO_ROOT,
            work_dir=self.tmp_path / "work_bin_verify",
            preset="native",
            local_bins={},
            build_jobs=1,
        )
        head_sha = subprocess.check_output(["git", "-C", str(mc.REPO_ROOT), "rev-parse", "HEAD"], text=True).strip().lower()
        build_calls = 0

        def stub_build_for_cache(wt: Path) -> Path:
            nonlocal build_calls
            build_calls += 1
            out = wt / ("built_cached.exe" if sys.platform == "win32" else "built_cached")
            out.write_bytes(b"original-built-binary")
            return out

        mgr._build_worktree = stub_build_for_cache  # type: ignore[method-assign]
        p1, h1, _ = mgr.resolve(head_sha, commit=head_sha, label="base", engine_kind="git")
        self.assertEqual(build_calls, 1)
        self.assertEqual(h1, hashlib.sha256(b"original-built-binary").hexdigest())
        # Tamper on disk -> 2nd resolve MUST raise & quarantine tampered binary.
        p1.write_bytes(b"tampered-binary-bytes")
        with self.assertRaisesRegex(RuntimeError, "mutated on disk"):
            mgr.resolve(head_sha, commit=head_sha, label="base", engine_kind="git")
        self.assertNotIn(head_sha, mgr._commit_cache)
        self.assertFalse(p1.exists(), "tampered cached binary must be quarantined off cache path")
        # 3rd resolve MUST NOT accept tampered bytes; it must cleanly rebuild original commit!
        p3, h3, _ = mgr.resolve(head_sha, commit=head_sha, label="base", engine_kind="git")
        self.assertEqual(build_calls, 2)
        self.assertEqual(h3, h1)
        # Simulated worker restart (fresh manager, cold cache) after offline tampering MUST fail & quarantine!
        p3.write_bytes(b"offline-tampered-bytes")
        mgr_restarted = mc.WorkerEngineManager(
            repo_dir=mc.REPO_ROOT,
            work_dir=self.tmp_path / "work_bin_verify",
            preset="native",
            local_bins={},
            build_jobs=1,
        )
        mgr_restarted._build_worktree = stub_build_for_cache  # type: ignore[method-assign]
        with self.assertRaisesRegex(RuntimeError, "mutated on disk"):
            mgr_restarted.resolve(head_sha, commit=head_sha, label="base", engine_kind="git")
        self.assertFalse(p3.exists())
        # Deleting sidecar on an unattested file MUST NOT trust it; cold cache quarantines and rebuilds cleanly.
        p3.write_bytes(b"unattested-injected-bytes")
        p4, h4, _ = mgr_restarted.resolve(head_sha, commit=head_sha, label="base", engine_kind="git")
        self.assertEqual(build_calls, 3)
        self.assertEqual(h4, h1)

        # Post-play binary mutation inside _play_one_task MUST fail closed.
        mut_bin = self.tmp_path / "mutating_bin"
        mut_bin.write_bytes(b"before-play")
        mut_sha = mt.sha256_file(mut_bin)
        orig_play = mt.play_opening_pair

        def mutating_play(**kwargs):
            mut_bin.write_bytes(b"after-play-tampered")
            return {
                "pair_idx": 0, "opening_id": "op0", "opening_moves": ["7,7"],
                "pair_bin": 2, "cand_wins": 1, "draws": 0, "cand_losses": 1,
                "game_cand_black": {"winner": "black", "end": "five", "forfeit": None, "plies": 11, "moves": ["7,7"], "search": []},
                "game_cand_white": {"winner": "black", "end": "five", "forfeit": None, "plies": 11, "moves": ["7,7"], "search": []},
            }

        mt.play_opening_pair = mutating_play  # type: ignore[assignment]
        try:
            mut_res = w._play_one_task(
                {"job_id": "j-mut", "config": {"mode": "movetime", "rule": "standard", "movetime": 50}},
                {"task_idx": 0, "pair_idx": 0, "matchup_id": 0, "lease_epoch": 1, "opening_id": "op0", "opening_moves": ["7,7"]},
                mut_bin, mut_sha, "external:a", "classical", None,
                mut_bin, mut_sha, "external:b", "classical", None,
                {"Threads": 1, "Rule": "standard"}, {"Threads": 1, "Rule": "standard"},
                None, 1.0, 0,
            )
            self.assertIsNotNone(mut_res)
            self.assertIn("mutated on disk", str(mut_res.get("fault") or ""))
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # 7. P2-5 & R2-P3-2: Server-side anomaly validation rejects non-numeric/out-of-range ply/clock_ms,
        #    bad cur_move, malformed/multiline moves, and duplicate coordinates.
        base_res = make_git_result(0, 1)
        for bad_patch in (
            {"anomalies": [{"kind": "low_clock", "severity": "warn", "game": "a", "side": "black", "clock_ms": "<img src=x>"}]},
            {"anomalies": [{"kind": "low_clock", "severity": "warn", "game": "a", "side": "black", "clock_ms": -1}]},
            {"anomalies": [{"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "ply": "<script>"}]},
            {"anomalies": [{"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "ply": 0}]},
            {"anomalies": [{"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "prev_ply": 999}]},
            {"anomalies": [{"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "move": "7,7\nquit"}]},
            {"anomalies": [{"kind": "mate_flip", "severity": "high", "game": "a", "side": "black", "cur_move": "bad"}]},
            {"anomaly_moves_a": ["7,7", "8,8\nsetoption name Rule value freestyle"]},
            {"anomaly_moves_a": ["7,7", "7,7"]},
            {"anomaly_moves_b": ["15,0"]},
        ):
            with self.assertRaises(ValueError):
                mc.validate_task_result_record({**base_res, **bad_patch})

        # 8. R2-P1-6 & R2-P2-7: SQLite trigger blocks legacy rule-less writes on Standard jobs; startup audit
        #    invalidates offline-poisoned Standard jobs; submit_results verifies pair_idx/matchup_id/opening_id!
        rb_db = self.tmp_path / "rollback_guard.db"
        rb_store = mc.ClusterStore(rb_db)
        try:
            rb_job = rb_store.create_sprt_job(
                {
                    "job_id": "sprt-rb-std",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "rule": "standard",
                    "mode": "movetime",
                    "openings": str(untagged_ov),
                    "max_pairs": 1,
                    "min_pairs": 1,
                    "no_nnue": True,
                }
            )
            cl_rb = rb_store.claim_tasks("w-rb", max_tasks=1, max_threads=1, worker_capabilities=["standard_rule"])
            t_rb = cl_rb["tasks"][0]
            # R2-P2-7: mismatched pair_idx / matchup_id / opening_id or missing fields rejected on Standard!
            good_std_res = {
                **make_git_result(t_rb["task_idx"], t_rb["lease_epoch"]),
                "rule": "standard",
                "pair_idx": t_rb["pair_idx"],
                "matchup_id": t_rb["matchup_id"],
                "opening_id": t_rb["opening_id"],
            }
            for bad_id_patch in (
                {"pair_idx": 99},
                {"matchup_id": 120},
                {"opening_id": "WRONG"},
                {"opening_id": None},
            ):
                with self.assertRaises(ValueError):
                    rb_store.submit_results("w-rb", rb_job["job_id"], [{**good_std_res, **bad_id_patch}])

            # R2-P1-6 layer 1: Raw SQL write simulating an old origin/master Coordinator (no 'rule' key) MUST be aborted by SQLite trigger!
            legacy_no_rule_json = json.dumps({k: v for k, v in good_std_res.items() if k != "rule"})
            with self.assertRaises(sqlite3.IntegrityError):
                rb_store.conn.execute(
                    "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=?",
                    (legacy_no_rule_json, rb_job["job_id"], t_rb["task_idx"]),
                )
            rb_store.conn.rollback()

            # R2-P1-6 layer 2: Even if an offline tool bypassed the trigger and marked the job H1_ACCEPTED,
            # reopening ClusterStore MUST audit non-freestyle done tasks and mark the job INVALID!
            rb_store.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_non_freestyle_rule_result")
            rb_store.conn.execute(
                "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=?",
                (legacy_no_rule_json, rb_job["job_id"], t_rb["task_idx"]),
            )
            rb_store.conn.execute("UPDATE jobs SET status='H1_ACCEPTED' WHERE job_id=?", (rb_job["job_id"],))
            rb_store.conn.commit()
        finally:
            rb_store.close()

        rb_store_reopened = mc.ClusterStore(rb_db)
        try:
            det = rb_store_reopened.get_job_detail("sprt-rb-std")
            self.assertEqual(det["status"], "INVALID")
            self.assertIn("without verified rule identity", str(det.get("fault_reason") or ""))
        finally:
            rb_store_reopened.close()

        # 9. T-R2-4: Real-protocol multi-weight Worker test running PRODUCTION mt.play_opening_pair() and
        #    PRODUCTION mt.UciEngine.configure() (mocking only wire send/wait with legal exact-5 play)!
        pw_dir = self.tmp_path / "proto_weights"
        pw_dir.mkdir()
        pw_free = pw_dir / "free.bin.lz4"
        pw_std = pw_dir / "std.bin.lz4"
        pw_free.write_bytes(b"real-proto-freestyle-net")
        pw_std.write_bytes(b"real-proto-standard-net")
        p_sha_free = mt.sha256_file(pw_free).lower()
        p_sha_std = mt.sha256_file(pw_std).lower()
        p_bin = self.tmp_path / "proto_engine"
        p_bin.write_bytes(b"proto-engine-binary")
        p_bin_sha = mt.sha256_file(p_bin).lower()

        self.store.create_sprt_job(
            {
                "job_id": "sprt-proto-std",
                "rule": "standard",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": 50,
                "openings": str(untagged_ov),
                "max_pairs": 1,
                "min_pairs": 1,
                "no_nnue": False,
                "nnue_sha256": p_sha_std,
                "no_draw_adjudication": True,
            }
        )
        self.store.create_sprt_job(
            {
                "job_id": "sprt-proto-free",
                "rule": "freestyle",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": 50,
                "openings": str(self.book),
                "max_pairs": 1,
                "min_pairs": 1,
                "no_nnue": False,
                "nnue_sha256": p_sha_free,
                "no_draw_adjudication": True,
            }
        )
        pw_args = mc.build_parser().parse_args(
            [
                "worker", "--server", self.url, "--token", self.token,
                "--worker-id", "w-proto-multi", "--repo", str(mc.REPO_ROOT),
                "--work-dir", str(self.tmp_path / "work_proto_multi"),
                "--nnue-dir", str(pw_dir), "--max-threads", "1", "--slots", "1",
                "--poll", "0.05", "--max-loops", "4",
            ]
        )
        pw_worker = mc.ClusterWorker(pw_args)
        pw_worker.engine_mgr.resolve = lambda ref, commit=None, label="", **kw: (p_bin, p_bin_sha, f"git:{commit}")  # type: ignore[method-assign]
        wire_sessions: list[list[str]] = []
        real_uci = mt.UciEngine

        class WireProtocolEngine(real_uci):
            def __init__(self, executable, timeout=60.0):
                self._setopts: list[str] = []
                self._moves: list[str] = []
                self.received_at = 0.0

            def send(self, command):
                mt.validate_uci_line(command)
                if command.startswith("setoption "):
                    self._setopts.append(command)
                elif command == "isready":
                    wire_sessions.append(list(self._setopts))
                elif command.startswith("position startpos moves "):
                    self._moves = command.split("moves ", 1)[1].split()
                elif command == "position startpos":
                    self._moves = []

            def wait(self, prefix, allow_info_string=False):
                self.received_at = time.monotonic()
                if prefix == "uciok":
                    return ["uciok"]
                if prefix == "bestmove ":
                    used = set(self._moves)
                    # Black plays (0,14)..(4,14) to form an exact 5; White plays (0,12),(2,12),...
                    target_line = [f"{x},14" for x in range(5)] if len(self._moves) % 2 == 0 else [f"{x},12" for x in (0, 2, 4, 6, 8, 10)]
                    mv = next(c for c in target_line if c not in used)
                    return [f"info depth 6 seldepth 8 score cp 20 nodes 10 pv {mv}", f"bestmove {mv}"]
                return ["readyok"]

            def close(self):
                pass

        orig_uci = mt.UciEngine
        mt.UciEngine = WireProtocolEngine  # type: ignore[assignment]
        try:
            pw_worker.run()
        finally:
            mt.UciEngine = orig_uci  # type: ignore[assignment]

        self.assertEqual(self.store.get_job_detail("sprt-proto-std")["status"], "INCONCLUSIVE")
        self.assertEqual(self.store.get_job_detail("sprt-proto-free")["status"], "INCONCLUSIVE")
        std_wire = [s for s in wire_sessions if "setoption name Rule value standard" in s]
        free_wire = [s for s in wire_sessions if "setoption name Rule value standard" not in s]
        self.assertGreaterEqual(len(std_wire), 4)
        self.assertGreaterEqual(len(free_wire), 4)
        for sess in std_wire:
            r_idx = sess.index("setoption name Rule value standard")
            n_idx = next(i for i, c in enumerate(sess) if c.startswith("setoption name NNUEFile value "))
            self.assertLess(r_idx, n_idx)
            self.assertIn(p_sha_std[:16], sess[n_idx])
        for sess in free_wire:
            self.assertFalse(any(c.startswith("setoption name Rule ") for c in sess))
            n_cmd = next(c for c in sess if c.startswith("setoption name NNUEFile value "))
            self.assertIn(p_sha_free[:16], n_cmd)

        # 10. T-R2-6: Behavioral JavaScript verification of Dashboard UCI copy & HTML escaping (when node is present).
        node_exe = shutil.which("node")
        if node_exe:
            js_test = r"""
const fs = require('fs');
const html = fs.readFileSync(process.argv[1], 'utf8').replace(/\r\n/g, '\n');
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) throw new Error('missing script tag');
const script = m[1];
const escMatch = script.match(/const esc = [^\n]+;/);
const renderMatch = script.match(/function renderJobWarnings\(job\) \{[\s\S]*?\n\}/);
if (!escMatch || !renderMatch) throw new Error('missing dashboard functions');
let copied = [];
let alerts = [];
const els = {
  'job-warnings-card': { classList: { add(){}, remove(){} } },
  'job-warnings-title': { textContent: '' },
  'job-warnings-sub': { textContent: '' },
  'job-warnings-body': {
    _html: '',
    set innerHTML(v) { this._html = v; },
    get innerHTML() { return this._html; },
    _btns: [],
    querySelectorAll() { return this._btns; }
  },
};
const $ = id => els[id];
const fmtCp = v => String(v);
const navigator = { clipboard: { writeText: async (t) => { copied.push(t); } } };
const alert = msg => { alerts.push(msg); };
const prompt = () => {};
const setTimeout = () => 0;
eval(escMatch[0] + '\n' + renderMatch[0]);

const runCase = async (job, moves) => {
  copied = []; alerts = [];
  const btn = { dataset: { copyUci: '0' }, textContent: '复制 UCI', onclick: null };
  els['job-warnings-body']._btns = [btn];
  renderJobWarnings({
    name: 't',
    ...job,
    anomalies: {
      high_count: 1, warn_count: 0, warnings: [],
      game_events: [{
        severity: 'high', kind: 'low_clock', opening_id: 'op1', task_idx: '<img src=x>',
        engine: 'A', side: 'black', prev_ply: '<b>1</b>', ply: '<b>2</b>', move: '7,7',
        clock_ms: '<svg onload=1>', moves
      }]
    }
  });
  const bodyHtml = els['job-warnings-body'].innerHTML;
  if (bodyHtml.includes('<img') || bodyHtml.includes('<svg') || bodyHtml.includes('<b>1</b>')) {
    throw new Error('unescaped HTML in dashboard output: ' + bodyHtml);
  }
  await btn.onclick();
  return { copied, alerts };
};

(async () => {
  const okStd = await runCase({ rule: 'standard' }, ['7,7', '8,8']);
  if (okStd.copied[0] !== 'setoption name Rule value standard\nposition startpos moves 7,7 8,8') throw new Error('bad std copy: ' + okStd.copied[0]);
  const okFree = await runCase({}, ['7,7', '8,8']);
  if (okFree.copied[0] !== 'setoption name Rule value freestyle\nposition startpos moves 7,7 8,8') throw new Error('bad free copy: ' + okFree.copied[0]);
  const dup = await runCase({ rule: 'standard' }, ['7,7', '7,7']);
  if (dup.copied.length !== 0 || dup.alerts.length !== 1) throw new Error('dup moves not blocked');
  const badCoord = await runCase({ rule: 'standard' }, ['7,7\nquit']);
  if (badCoord.copied.length !== 0 || badCoord.alerts.length !== 1) throw new Error('bad coord not blocked');
  const okRenju = await runCase({ rule: 'renju' }, ['7,7', '8,8']);
  if (okRenju.copied[0] !== 'setoption name Rule value renju\nposition startpos moves 7,7 8,8') throw new Error('bad renju copy: ' + okRenju.copied[0]);
  const badRule = await runCase({ rule: 'caro' }, ['7,7', '8,8']);
  if (badRule.copied.length !== 0 || badRule.alerts.length !== 1) throw new Error('unknown rule not blocked');
  console.log('DASHBOARD_JS_OK');
})().catch(e => { console.error(e); process.exit(1); });
"""
            res = subprocess.run(
                [node_exe, "-e", js_test, str(mc.DASHBOARD_TEMPLATE)],
                capture_output=True,
                text=True,
                encoding="utf-8",
            )
            self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
            self.assertIn("DASHBOARD_JS_OK", res.stdout)

        # 11. R3-P2-3: Standard lease reporting rule-less forfeit MUST succeed & mark job INVALID (not trigger IntegrityError).
        std_book = self.tmp_path / "std_r3_book.json"
        std_book.write_text(
            json.dumps({
                "rule": "standard",
                "openings": [
                    {"id": "std_r3_0", "moves": ["7,7", "8,8"]},
                    {"id": "std_r3_1", "moves": ["7,7", "6,8"]},
                ],
            }),
            encoding="utf-8",
        )
        forfeit_store = mc.ClusterStore(self.tmp_path / "std_forfeit.db")
        try:
            f_jid = forfeit_store.create_sprt_job({
                "job_id": "sprt-std-forfeit",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "rule": "standard",
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(std_book),
                "max_pairs": 1,
                "min_pairs": 1,
            })["job_id"]
            cl_ff = forfeit_store.claim_tasks(
                "w-ff", max_tasks=1, max_threads=1, has_nnue=False,
                worker_capabilities=list(mc.WORKER_CAPABILITIES),
            )
            t_ff = cl_ff["tasks"][0]
            ff_resp = forfeit_store.submit_results(
                "w-ff", f_jid, [{"task_idx": t_ff["task_idx"], "lease_epoch": t_ff["lease_epoch"], "forfeit": "black flagged"}]
            )
            self.assertEqual(ff_resp["job_status"], "INVALID")
            self.assertEqual(forfeit_store.get_job_detail(f_jid)["status"], "INVALID")
        finally:
            forfeit_store.close()

        # 12. R3-P2-2: Startup audit invalidates a Standard job containing a done task with result_json IS NULL.
        null_res_db = self.tmp_path / "std_null_res.db"
        null_store = mc.ClusterStore(null_res_db)
        try:
            n_jid = null_store.create_sprt_job({
                "job_id": "sprt-std-null-res",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "rule": "standard",
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(std_book),
                "max_pairs": 1,
                "min_pairs": 1,
            })["job_id"]
            with null_store._tx():
                null_store.conn.execute("UPDATE tasks SET state='done', result_json=NULL WHERE job_id=? AND task_idx=0", (n_jid,))
                null_store.conn.execute("UPDATE jobs SET status='H1_ACCEPTED' WHERE job_id=?", (n_jid,))
        finally:
            null_store.close()
        null_reopened = mc.ClusterStore(null_res_db)
        try:
            self.assertEqual(null_reopened.get_job_detail(n_jid)["status"], "INVALID")
        finally:
            null_reopened.close()

        # 13. R3-P1-5: Cluster SPRT rejects asymmetric Hash overrides in base_opts/cand_opts (create_sprt_job + Worker).
        with self.assertRaisesRegex(ValueError, "conflicts with declared hash_mb=32"):
            self.store.create_sprt_job({
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "rule": "standard",
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "hash_mb": 32,
                "cand_opts": {"Hash": 128},
                "openings": str(std_book),
                "max_pairs": 1,
                "min_pairs": 1,
            })
        with self.assertRaisesRegex(ValueError, "conflicts with declared hash_mb=32"):
            mc.sanitize_and_validate_threads({"hash": 64}, 1, "worker-cand", expected_hash_mb=32)

        # 14. R3-P2-7: load_and_schedule_openings reads opening file once so hash always matches scheduled openings.
        read_count = 0
        orig_read_bytes = Path.read_bytes

        def counting_read(self_p: Path):
            nonlocal read_count
            if self_p.resolve() == std_book.resolve():
                read_count += 1
            return orig_read_bytes(self_p)

        with patch.object(Path, "read_bytes", counting_read):
            sched_once, sha_once = mc.load_and_schedule_openings(std_book, 2, 42, "movetime", None, rule="standard")
        self.assertEqual(read_count, 1)
        self.assertEqual(len(sched_once), 2)
        self.assertEqual(sha_once, mt.sha256_file(std_book))

        # 15. R5-P1-1 & T-R5-1: Producer-to-consumer E2E test — real detect_pair_anomalies() phantom_win
        #     (both new cur_move=None and legacy cur_move="") MUST be accepted on Freestyle & Standard jobs
        #     and recorded as an advisory warning, NEVER turning the job INVALID!
        for ph_rule, ph_book in (("freestyle", self.book), ("standard", std_book)):
            ph_store = mc.ClusterStore(self.tmp_path / f"ph_{ph_rule}.db")
            try:
                ph_jid = ph_store.create_sprt_job({
                    "job_id": f"sprt-ph-{ph_rule}",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "rule": ph_rule,
                    "no_nnue": True,
                    "mode": "movetime",
                    "movetime": 50,
                    "openings": str(ph_book),
                    "max_pairs": 2,
                    "min_pairs": 2,
                })["job_id"]
                cl_ph = ph_store.claim_tasks(
                    "w-ph", max_tasks=2, max_threads=1, has_nnue=False,
                    worker_capabilities=list(mc.WORKER_CAPABILITIES),
                )
                self.assertEqual(len(cl_ph["tasks"]), 2)
                for idx_t, t_ph in enumerate(cl_ph["tasks"]):
                    op_mvs = list(t_ph["opening_moves"])
                    # Legal 9-ply black win where white erroneously reported exact +31995 mate on move 4 -> phantom_win.
                    g_ph = {
                        "winner": "black",
                        "end": "five",
                        "forfeit": None,
                        "plies": 9,
                        "opening_plies": len(op_mvs),
                        "moves": op_mvs + ["0,0", "0,14", "1,0", "1,14", "2,0", "2,14", "3,0", "3,14", "4,0"][: 9 - len(op_mvs)],
                        "search": [
                            {"depth": 8, "score": 0, "bound": None, "nodes": 100, "ms": 5.0},
                            {"depth": 8, "score": 31995, "bound": None, "nodes": 100, "ms": 5.0},
                        ] + [{"depth": 8, "score": 0, "bound": None, "nodes": 100, "ms": 5.0}] * (9 - len(op_mvs) - 2),
                    }
                    pair_ph = {
                        "pair_idx": t_ph["pair_idx"],
                        "opening_id": t_ph["opening_id"],
                        "opening_moves": op_mvs,
                        "game_cand_black": g_ph,
                        "game_cand_white": {**g_ph, "search": [{"depth": 8, "score": 0, "bound": None, "nodes": 100, "ms": 5.0}] * (9 - len(op_mvs))},
                    }
                    anoms_ph = mt.detect_pair_anomalies(pair_ph, max_per_game=3)
                    self.assertTrue(any(ev["kind"] == "phantom_win" for ev in anoms_ph), anoms_ph)
                    if idx_t == 1:
                        # Simulate a legacy origin/master worker emitting cur_move="" for phantom_win.
                        for ev in anoms_ph:
                            if ev["kind"] == "phantom_win":
                                ev["cur_move"] = ""
                    rec_ph = {
                        **make_git_result(t_ph["task_idx"], t_ph["lease_epoch"], pair_bin=2, wins=1, draws=0, losses=1),
                        "pair_idx": t_ph["pair_idx"],
                        "matchup_id": t_ph["matchup_id"],
                        "opening_id": t_ph["opening_id"],
                        "rule": ph_rule,
                        "anomalies": anoms_ph,
                        "anomaly_moves_a": g_ph["moves"],
                    }
                    resp_ph = ph_store.submit_results("w-ph", ph_jid, [rec_ph])
                    self.assertEqual(resp_ph["accepted"], 1, (ph_rule, idx_t, resp_ph))
                det_ph = ph_store.get_job_detail(ph_jid)
                self.assertNotEqual(det_ph["status"], "INVALID", det_ph)
                self.assertTrue(
                    any(ev["kind"] == "phantom_win" for ev in det_ph["anomalies"]["game_events"]),
                    det_ph["anomalies"],
                )
            finally:
                ph_store.close()

    def test_renju_rule_dual_weight_capability_gating_and_e2e(self) -> None:
        # 1. /api/health advertises 'renju_rule' alongside 'standard_rule'.
        health = mc.http_json(self.url, "/api/health", "GET", None, self.token)
        self.assertIn("standard_rule", health["capabilities"])
        self.assertIn("renju_rule", health["capabilities"])

        # 2. normalize_job_nnue_pins & verify_reported_nnue_identity enforce dual-weight invariants.
        sha_b = "1" * 64
        sha_w = "2" * 64
        sha_s = "3" * 64
        self.assertEqual(mc.normalize_job_nnue_pins(True, None, sha_b, sha_w), (None, sha_b, sha_w))
        for bad_args in (
            (False, None, sha_b, sha_w),
            (True, sha_s, sha_b, sha_w),
            (True, None, sha_b, None),
            (True, None, None, sha_w),
            (True, None, "not-a-sha", sha_w),
        ):
            with self.assertRaises(ValueError):
                mc.normalize_job_nnue_pins(*bad_args)

        mc.verify_reported_nnue_identity(
            use_nnue=True,
            required_sha256=None,
            required_black_sha256=sha_b,
            required_white_sha256=sha_w,
            base_mode="nnue",
            base_sha256=None,
            base_black_sha256=sha_b,
            base_white_sha256=sha_w,
            cand_mode="nnue",
            cand_sha256=None,
            cand_black_sha256=sha_b,
            cand_white_sha256=sha_w,
            context="dual-ok",
        )
        # Swapped black/white, stray single sha, or base!=cand MUST fail!
        for bad_kwargs in (
            {"base_black_sha256": sha_w, "base_white_sha256": sha_b, "cand_black_sha256": sha_w, "cand_white_sha256": sha_b},
            {"base_sha256": sha_s, "base_black_sha256": sha_b, "base_white_sha256": sha_w, "cand_black_sha256": sha_b, "cand_white_sha256": sha_w},
            {"base_black_sha256": sha_b, "base_white_sha256": sha_w, "cand_black_sha256": sha_b, "cand_white_sha256": sha_s},
        ):
            with self.assertRaises(ValueError):
                mc.verify_reported_nnue_identity(
                    use_nnue=True,
                    required_sha256=None,
                    required_black_sha256=sha_b,
                    required_white_sha256=sha_w,
                    base_mode="nnue",
                    base_sha256=bad_kwargs.get("base_sha256"),
                    base_black_sha256=bad_kwargs["base_black_sha256"],
                    base_white_sha256=bad_kwargs["base_white_sha256"],
                    cand_mode="nnue",
                    cand_sha256=None,
                    cand_black_sha256=bad_kwargs["cand_black_sha256"],
                    cand_white_sha256=bad_kwargs["cand_white_sha256"],
                    context="dual-bad",
                )

        # 3. ensure_coordinator_supports_rule blocks Renju & dual-weight submissions against a Standard-only Coordinator!
        renju_book = self.tmp_path / "renju_cluster_book.json"
        renju_book.write_text(
            json.dumps({"rule": "renju", "openings": [{"id": "rj-0", "moves": ["7,7", "7,8", "8,8"]}]}),
            encoding="utf-8",
        )
        wb = self.tmp_path / "renju_b.bin.lz4"
        ww = self.tmp_path / "renju_w.bin.lz4"
        wb.write_bytes(b"cluster-renju-black")
        ww.write_bytes(b"cluster-renju-white")
        wb_sha = mt.sha256_file(wb).lower()
        ww_sha = mt.sha256_file(ww).lower()

        orig_http = mc.http_json
        post_calls: list[str] = []

        def std_only_coord(server, path, method="GET", payload=None, token=None, timeout=30.0):
            if path == "/api/health":
                return {"ok": True, "protocol_version": 2, "capabilities": ["standard_rule"]}
            if method == "POST":
                post_calls.append(path)
            return orig_http(server, path, method, payload, token, timeout)

        mc.http_json = std_only_coord  # type: ignore[assignment]
        try:
            rj_cli = mc.build_parser().parse_args([
                "submit-sprt", "--server", self.url, "--token", self.token,
                "--repo", str(mc.REPO_ROOT), "--rule", "renju",
                "--nnue-black", str(wb), "--nnue-white", str(ww),
                "--base-ref", COMMIT_A, "--cand-ref", COMMIT_B,
                "--openings", str(renju_book), "--mode", "movetime", "--max-pairs", "1",
            ])
            with self.assertRaisesRegex(RuntimeError, "renju_rule"):
                mc.cmd_submit_sprt(rj_cli)
            self.assertEqual(post_calls, [])
        finally:
            mc.http_json = orig_http  # type: ignore[assignment]

        # 4. Create dual-weight Renju SPRT job; verify Standard-only worker & partial-weight worker CANNOT claim it,
        #    while a Renju-capable worker with BOTH weights CAN claim it, execute it, and pass Coordinator verification.
        jid = self.store.create_sprt_job({
            "job_id": "sprt-renju-dual",
            "name": "Renju Dual NNUE SPRT",
            "rule": "renju",
            "base_ref": COMMIT_A,
            "cand_ref": COMMIT_B,
            "mode": "movetime",
            "movetime": 50,
            "openings": str(renju_book),
            "max_pairs": 1,
            "min_pairs": 1,
            "no_nnue": False,
            "nnue_black_sha256": wb_sha,
            "nnue_white_sha256": ww_sha,
        })["job_id"]

        # Re-open DB to verify startup migration does NOT invalidate valid dual-weight jobs!
        reopened = mc.ClusterStore(self.store.db_path, repo_dir=mc.REPO_ROOT)
        try:
            self.assertEqual(reopened.get_job_detail(jid)["status"], "queued")
        finally:
            reopened.close()

        # Standard-only worker (lacking 'renju_rule') MUST NOT claim the Renju job.
        cl_std_only = self.store.claim_tasks(
            "w-std-only", max_tasks=1, max_threads=1, has_nnue=True,
            nnue_sha256s=[wb_sha, ww_sha], worker_capabilities=["draw_grace", "standard_rule"],
        )
        self.assertIsNone(cl_std_only["job"])

        # Renju worker with ONLY black weight (missing white) MUST NOT claim the dual-weight job.
        cl_half = self.store.claim_tasks(
            "w-half", max_tasks=1, max_threads=1, has_nnue=True,
            nnue_sha256s=[wb_sha], worker_capabilities=list(mc.WORKER_CAPABILITIES),
        )
        self.assertIsNone(cl_half["job"])

        # R1-P2-02: Renju worker that OMITS all weight inventory fields MUST NOT claim a dual-weight job!
        cl_omitted = self.store.claim_tasks(
            "w-omit-inv", max_tasks=1, max_threads=1,
            has_nnue=None, nnue_sha256=None, nnue_sha256s=None,
            worker_capabilities=list(mc.WORKER_CAPABILITIES),
        )
        self.assertIsNone(cl_omitted["job"])

        # End-to-end ClusterWorker run with `--nnue-black` + `--nnue-white` using a rejudge-verified Renju game!
        seen_play_calls: list[dict] = []

        def fake_play_pair(**kwargs):
            seen_play_calls.append(dict(kwargs))
            op = kwargs["opening"]
            # Real rejudge-verified Renju White win (5-in-a-row along row 14) with zero illegal moves!
            op_mvs = list(op["moves"])
            tail = ["0,0", "0,14", "1,0", "1,14", "2,0", "2,14", "3,0", "3,14", "5,0", "4,14"]
            # op_mvs has 3 plies (B, W, B) -> next is White (ply 4): place White on row 14, Black on row 0 (no 5).
            mvs_full = op_mvs + ["0,14", "0,0", "1,14", "1,0", "2,14", "2,0", "3,14", "5,0", "4,14"]
            g_white_win = {
                "winner": "white", "end": "five", "forfeit": None,
                "plies": len(mvs_full), "opening_plies": len(op_mvs),
                "moves": mvs_full,
                "search": [{"depth": 6, "score": 0, "bound": None, "nodes": 50, "ms": 2.0, "pv": [mv]} for mv in mvs_full[len(op_mvs):]],
            }
            w_chk, p_chk = mt.rejudge_game(g_white_win, op_mvs, draw_adj=None, rule="renju")
            assert w_chk == "white" and p_chk == [], (w_chk, p_chk)
            return {
                "pair_idx": kwargs["pair_idx"], "opening_id": op["id"], "opening_moves": op_mvs,
                "game_cand_black": g_white_win, "game_cand_white": g_white_win,
                "cand_wins": 1, "draws": 0, "cand_losses": 1, "pair_bin": 2,
            }

        w_args = mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token,
            "--name", "renju-node", "--worker-id", "w-renju-e2e",
            "--work-dir", str(self.tmp_path / "w_renju_work"),
            "--nnue-black", str(wb), "--nnue-white", str(ww),
            "--max-threads", "1", "--slots", "1", "--poll", "0.05", "--max-loops", "1",
        ])
        worker = mc.ClusterWorker(w_args)
        dummy_bin = self.tmp_path / "dummy_renju_bin"
        dummy_bin.write_bytes(b"renju-bin")
        dummy_sha = mt.sha256_file(dummy_bin).lower()

        # R1-P3-02: _probe_worker_nps must never collide cache keys when dual-weight digests are omitted!
        wb2 = self.tmp_path / "renju_b2.bin.lz4"
        ww2 = self.tmp_path / "renju_w2.bin.lz4"
        wb2.write_bytes(b"cluster-renju-black-2")
        ww2.write_bytes(b"cluster-renju-white-2")
        probe_calls: list[tuple] = []

        def fake_measure_nps(bpath, npath, concurrency, **kw):
            probe_calls.append((kw.get("nnue_black"), kw.get("nnue_white")))
            return {"median_nps": 100000 + len(probe_calls) * 1000, "nnue_info": "yes (AVX2/FMA)"}

        orig_nps = mt.measure_concurrent_nps
        mt.measure_concurrent_nps = fake_measure_nps  # type: ignore[assignment]
        try:
            n1 = worker._probe_worker_nps(dummy_bin, dummy_sha, True, 1, nnue_black_path=wb, nnue_white_path=ww, rule="renju")
            n2 = worker._probe_worker_nps(dummy_bin, dummy_sha, True, 1, nnue_black_path=wb2, nnue_white_path=ww2, rule="renju")
            n3 = worker._probe_worker_nps(dummy_bin, dummy_sha, True, 1, nnue_black_path=wb, nnue_white_path=ww, rule="renju")
            self.assertNotEqual(n1, n2, "different dual-weight pairs must not collide in NPS cache")
            self.assertEqual(n1, n3, "identical dual-weight pair should reuse NPS cache")
            self.assertEqual(len(probe_calls), 2)
        finally:
            mt.measure_concurrent_nps = orig_nps  # type: ignore[assignment]

        orig_play = mt.play_opening_pair
        mt.play_opening_pair = fake_play_pair  # type: ignore[assignment]
        worker.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        self.assertEqual(len(seen_play_calls), 1)
        self.assertEqual(seen_play_calls[0]["rule"], "renju")
        self.assertEqual(seen_play_calls[0]["base_opts"]["Rule"], "renju")
        self.assertIn("NNUEBlackFile", seen_play_calls[0]["base_opts"])
        self.assertIn("NNUEWhiteFile", seen_play_calls[0]["base_opts"])
        self.assertNotIn("NNUEFile", seen_play_calls[0]["base_opts"])
        det = self.store.get_job_detail(jid)
        self.assertEqual(det["rule"], "renju")
        self.assertEqual(det["done_tasks"], 1)
        self.assertNotEqual(det["status"], "INVALID", det)

    def test_async_spsa_catalog_antigaming_draining_and_full_pipeline_e2e(self) -> None:
        """Full E2E: SearchParams catalog, D4 held-out book block, SPSA draining reconciliation, SPSA -> STC (H1) -> Held-out LTC, and only_job_id safety."""
        # 1. Pure-Python SearchParams catalog resolves rule-specific defaults without needing a binary.
        fs_params = {p["name"]: p for p in mc.load_tunable_params_from_source(REPO_ROOT, rule="freestyle")}
        rj_params = {p["name"]: p for p in mc.load_tunable_params_from_source(REPO_ROOT, rule="renju")}
        self.assertIn("NNUEValueScale", fs_params)
        self.assertIn("PolicyLmrBias", rj_params)
        parsed_spec = mc.parse_param_spec("PolicyLmrBias=480:300:650:12")
        self.assertEqual(parsed_spec["initial"], 480.0)
        self.assertEqual(parsed_spec["step"], 12.0)

        # 2. Anti-gaming (P1-03): SPSA MUST refuse held-out LTC books by path AND by D4-symmetric content even when renamed!
        ltc_book = write_tiny_openings(self.tmp_path / "ltc_validate_256.json", 4)
        with self.assertRaises(ValueError):
            self.store.create_spsa_job(
                {
                    "name": "bad-ltc-name",
                    "engine_ref": COMMIT_A,
                    "no_nnue": True,
                    "openings": str(ltc_book),
                    "params": [parsed_spec],
                    "total_batches": 2,
                    "pairs_per_batch": 1,
                }
            )
        real_ltc_data = json.loads(mt.DEFAULT_LTC_OPENINGS.read_text(encoding="utf-8"))
        disguised_book = self.tmp_path / "campaign_openings.json"
        disguised_book.write_text(
            json.dumps({"openings": real_ltc_data["openings"][:3]}),
            encoding="utf-8",
        )
        with self.assertRaises(ValueError) as d4_ctx:
            self.store.create_spsa_job(
                {
                    "name": "bad-ltc-content",
                    "engine_ref": COMMIT_A,
                    "no_nnue": True,
                    "openings": str(disguised_book),
                    "params": [parsed_spec],
                    "total_batches": 2,
                    "pairs_per_batch": 1,
                }
            )
        self.assertIn("symmetries", str(d4_ctx.exception).lower())

        # 3. Exact --total-pairs remainder (P3-01) and initial SPSA slot cap (P3-03).
        stc_book = write_tiny_openings(self.tmp_path / "stc_tune_test.json", 30)
        rem_resp = self.store.create_spsa_job(
            {
                "name": "rem-pairs-check",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "openings": str(stc_book),
                "pairs_per_batch": 2,
                "total_pairs": 3,
                "params": [parsed_spec],
            }
        )
        self.assertEqual(rem_resp["total_batches"], 2)
        self.assertEqual(rem_resp["total_pairs"], 3)
        rem_rows = self.store.conn.execute(
            "SELECT opening_moves_json FROM tasks WHERE job_id=? ORDER BY task_idx ASC",
            (rem_resp["job_id"],),
        ).fetchall()
        self.assertEqual([len(json.loads(r["opening_moves_json"])) for r in rem_rows], [2, 1])
        self.store.cancel_job(rem_resp["job_id"])

        # 4. Create an async SPSA job (12 batches, tail_frac=0.5 -> EXACT 6 tail samples) chained with STC -> Held-out LTC.
        resp = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "spsa",
                "name": "e2e-async-spsa",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "hash_mb": 16,
                "openings": str(stc_book),
                "pairs_per_batch": 2,
                "total_batches": 12,
                "lr": 0.40,
                "A": 2.0,
                "tail_frac": 0.5,
                "params": [
                    {"name": "NNUEValueScale", "initial": 100, "min": 60, "max": 140, "step": 8},
                    {"name": "PolicyLmrBias", "initial": 480, "min": 300, "max": 650, "step": 8},
                ],
                "follow_up": {
                    "kind": "sprt",
                    "preset": "stc",
                    "mode": "nodes",
                    "nodes": 500,
                    "elo0": 0.0,
                    "elo1": 40.0,
                    "min_pairs": 10,
                    "max_pairs": 30,
                    "openings": str(stc_book),
                    "follow_up": {
                        "kind": "sprt",
                        "preset": "ltc",
                        "mode": "nodes",
                        "nodes": 500,
                        "elo0": 0.0,
                        "elo1": 40.0,
                        "min_pairs": 10,
                        "max_pairs": 20,
                        "openings": str(ltc_book),
                    },
                },
            },
            self.token,
        )
        spsa_jid = resp["job_id"]
        self.assertEqual(resp["kind"], "spsa")
        self.assertEqual(resp["total_batches"], 12)

        # Verify overview exposes aligned params_count and follow_up_preset before completion (P2-03).
        ov_pre = mc.http_json(self.url, "/api/overview")
        spsa_ov = next(j for j in ov_pre["jobs"] if j["job_id"] == spsa_jid)
        self.assertEqual(spsa_ov["spsa"]["params_count"], 2)
        self.assertEqual(spsa_ov["follow_up_preset"], "stc")

        # Verify P3-03: worker with slots=2, max_threads=8 claims at most 2 SPSA batches (not 4).
        c_cap = self.store.claim_tasks(
            "slot-cap-w",
            max_tasks=4,
            max_threads=8,
            worker_slots=2,
            has_nnue=False,
            worker_capabilities=mc.WORKER_CAPABILITIES,
        )
        self.assertEqual(len(c_cap["tasks"]), 2)
        self.store.release_tasks("slot-cap-w", spsa_jid)

        # Verify P1-01: dead worker claims task 0 epoch 1, heartbeats go stale -> reclaimed.
        # Until epoch 1 reconciles, SPSA MUST hold in 'draining' and MUST NOT spawn STC!
        c_dead = self.store.claim_tasks(
            "dead-worker",
            max_tasks=1,
            max_threads=1,
            has_nnue=False,
            worker_capabilities=mc.WORKER_CAPABILITIES,
        )
        dead_t0 = c_dead["tasks"][0]
        self.assertEqual(dead_t0["lease_epoch"], 2)
        self.store.upsert_worker_heartbeat({"worker_id": "dead-worker", "name": "dead-worker", "slots": 1})
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE workers SET last_seen=? WHERE worker_id='dead-worker'",
                (mc.utc_now() - mc.DEFAULT_HEARTBEAT_RECLAIM_S - 30.0,),
            )

        dummy_bin = self.tmp_path / "dummy_spsa_bin"
        dummy_bin.write_bytes(b"spsa-bin-v1")
        dummy_sha = mt.sha256_file(dummy_bin).lower()

        def make_consistent_game(op_moves: list[str], winner: str) -> dict[str, Any]:
            # Self-consistent mock game: plies == len(moves), end matches winner/draw.
            seq = list(op_moves) + ["10,10", "11,11", "10,11"]
            return {
                "winner": winner,
                "end": "draw_adjudicated_score" if winner == "draw" else "five",
                "forfeit": None,
                "plies": len(seq),
                "opening_plies": len(op_moves),
                "moves": seq,
                "search": [{"depth": 10, "nps": 250000}],
            }

        def fake_spsa_play(**kwargs: Any) -> dict[str, Any]:
            c_opts = kwargs["cand_opts"]
            b_opts = kwargs["base_opts"]
            score_c = 1.5 * (int(c_opts.get("NNUEValueScale", 100)) - 100) - (int(c_opts.get("PolicyLmrBias", 480)) - 480)
            score_b = 1.5 * (int(b_opts.get("NNUEValueScale", 100)) - 100) - (int(b_opts.get("PolicyLmrBias", 480)) - 480)
            op = kwargs["opening"]
            if score_c > score_b:
                g_cb = make_consistent_game(op["moves"], "black")
                g_cw = make_consistent_game(op["moves"], "white")
                cw, dr, cl, pbin = 2, 0, 0, 4
            elif score_c < score_b:
                g_cb = make_consistent_game(op["moves"], "white")
                g_cw = make_consistent_game(op["moves"], "black")
                cw, dr, cl, pbin = 0, 0, 2, 0
            else:
                g_cb = make_consistent_game(op["moves"], "black")
                g_cw = make_consistent_game(op["moves"], "black")
                cw, dr, cl, pbin = 1, 0, 1, 2
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": op["id"],
                "opening_moves": op["moves"],
                "game_cand_black": g_cb,
                "game_cand_white": g_cw,
                "cand_wins": cw,
                "draws": dr,
                "cand_losses": cl,
                "pair_bin": pbin,
            }

        w_args = mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token,
            "--name", "spsa-worker-2slot", "--worker-id", "w-spsa-2slot",
            "--work-dir", str(self.tmp_path / "w_spsa_work"),
            "--nnue", "<internal>",
            "--max-threads", "2", "--slots", "2", "--poll", "0.02",
            "--idle-exit-seconds", "0.15",
        ])
        worker = mc.ClusterWorker(w_args)
        worker.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
        orig_play = mt.play_opening_pair
        mt.play_opening_pair = fake_spsa_play  # type: ignore[assignment]
        try:
            worker.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        # Worker wrote clean_shutdown.json after flushing all results.
        self.assertTrue(worker.clean_shutdown_marker.is_file())
        # SPSA MUST hold in 'draining' with NO spawned STC yet because dead-worker epoch 1 is unreconciled!
        det_drain = mc.http_json(self.url, f"/api/jobs/{spsa_jid}")
        self.assertEqual(det_drain["status"], "draining")
        self.assertEqual(det_drain["pending_decision"], "COMPLETED")
        self.assertIsNone(det_drain["spawned_job_id"])

        # Now dead-worker reconnects and submits a clean late result for epoch 1 -> reconciles & completes SPSA!
        self.store.submit_results(
            "dead-worker",
            spsa_jid,
            [
                {
                    "task_idx": dead_t0["task_idx"],
                    "lease_epoch": dead_t0["lease_epoch"],
                    "pair_idx": dead_t0["pair_idx"],
                    "matchup_id": 0,
                    "opening_id": dead_t0["opening_id"],
                    "rule": "freestyle",
                    "spsa_pairs": 2,
                    "wins": 2,
                    "draws": 0,
                    "losses": 2,
                    "forfeit": None,
                    "base_sha256": dummy_sha,
                    "cand_sha256": dummy_sha,
                    "base_source": f"git:{COMMIT_A}",
                    "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical",
                    "cand_nnue_mode": "classical",
                }
            ],
        )

        det = mc.http_json(self.url, f"/api/jobs/{spsa_jid}")
        self.assertEqual(det["status"], "COMPLETED")
        self.assertEqual(det["spsa"]["updates_done"], 12)
        self.assertEqual(det["spsa"]["pairs_done"], 24)
        # Exact Polyak-Ruppert tail sample count (P2-07): 12 * 0.5 == exact 6!
        self.assertEqual(det["spsa"]["avg_tail_count"], 6)
        self.assertGreater(det["spsa"]["avg_tail_int"]["NNUEValueScale"], 100)
        self.assertLess(det["spsa"]["avg_tail_int"]["PolicyLmrBias"], 480)
        self.assertIn("p.nnueValueScale =", det["spsa"]["cpp_snippet"])
        self.assertIn("p.policyLmrBias =", det["spsa"]["cpp_snippet"])
        # Verify finite trajectory coordinates (P2-03) and SPSA pair accounting (P3-02).
        self.assertEqual(len(det["spsa_trajectory"]), 12)
        for idx, pt in enumerate(det["spsa_trajectory"], start=1):
            self.assertEqual(pt["k"], idx)
            self.assertEqual(pt["update"], idx)
            self.assertTrue(mc.math.isfinite(float(pt["theta"]["NNUEValueScale"])))
        ov_post = mc.http_json(self.url, "/api/overview")
        self.assertEqual(ov_post["stats"]["total_pairs_done"], 24)
        self.assertEqual(det["worker_breakdown"][0]["pairs"], 24)

        # Stage 2: Auto-spawned STC SPRT carries Polyak-Ruppert tail average; drive STC to real H1_ACCEPTED -> spawns Stage 3 Held-out LTC!
        spawned_stc_id = det["spawned_job_id"]
        self.assertTrue(spawned_stc_id)
        stc_det = mc.http_json(self.url, f"/api/jobs/{spawned_stc_id}")
        self.assertEqual(stc_det["kind"], "sprt")
        self.assertEqual(stc_det["config"]["parent_job_id"], spsa_jid)
        self.assertEqual(stc_det["config"]["cand_opts"]["NNUEValueScale"], det["spsa"]["avg_tail_int"]["NNUEValueScale"])
        self.assertEqual(stc_det["config"]["cand_opts"]["PolicyLmrBias"], det["spsa"]["avg_tail_int"]["PolicyLmrBias"])

        while True:
            cl_stc = self.store.claim_tasks("stc-driver", max_tasks=4, max_threads=4, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES)
            if not cl_stc["job"] or cl_stc["job"]["job_id"] != spawned_stc_id:
                break
            win_batch = [
                make_git_result(t["task_idx"], t["lease_epoch"], wins=2, draws=0, losses=0, pair_bin=4, base_commit=COMMIT_A, cand_commit=COMMIT_A)
                for t in cl_stc["tasks"]
            ]
            sub_stc = self.store.submit_results("stc-driver", spawned_stc_id, win_batch)
            if sub_stc["job_status"] == "H1_ACCEPTED":
                break
        stc_final = mc.http_json(self.url, f"/api/jobs/{spawned_stc_id}")
        self.assertEqual(stc_final["status"], "H1_ACCEPTED")
        spawned_ltc_id = stc_final["spawned_job_id"]
        self.assertTrue(spawned_ltc_id, "STC H1_ACCEPTED must automatically spawn Stage-3 Held-out LTC job")
        ltc_det = mc.http_json(self.url, f"/api/jobs/{spawned_ltc_id}")
        self.assertEqual(ltc_det["config"]["parent_job_id"], spawned_stc_id)
        self.assertEqual(ltc_det["config"]["preset"], "ltc")
        self.assertEqual(ltc_det["config"]["cand_opts"]["NNUEValueScale"], det["spsa"]["avg_tail_int"]["NNUEValueScale"])

        # 5. Legacy Coordinator only_job_id compatibility (P1-02):
        #    When /api/health lacks 'only_job_id', worker skips replenish; and if a Coordinator ever ignores
        #    only_job_id and returns a foreign job, worker immediately releases those leases without leaking.
        self.store.cancel_job(spawned_ltc_id)
        j_a = self.store.create_sprt_job({"name": "job-A", "preset": "stc", "base_ref": COMMIT_A, "cand_ref": COMMIT_B, "no_nnue": True, "mode": "nodes", "nodes": 500, "openings": str(stc_book), "max_pairs": 2})["job_id"]
        j_b = self.store.create_sprt_job({"name": "job-B", "preset": "stc", "base_ref": COMMIT_A, "cand_ref": COMMIT_B, "no_nnue": True, "mode": "nodes", "nodes": 500, "openings": str(stc_book), "max_pairs": 2})["job_id"]
        w_leg_args = mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token,
            "--name", "compat-w", "--worker-id", "w-compat-2slot",
            "--work-dir", str(self.tmp_path / "w_compat"),
            "--nnue", "<internal>", "--max-threads", "2", "--slots", "2", "--poll", "0.02", "--max-loops", "2",
        ])
        w_compat = mc.ClusterWorker(w_leg_args)
        w_compat.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
        w_compat._coordinator_caps = {"only_job_id"}
        orig_http = mc.http_json
        cl_a = self.store.claim_tasks("w-compat-2slot", max_tasks=2, max_threads=2, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES)
        self.assertEqual(cl_a["job"]["job_id"], j_a)
        self.assertEqual(len(cl_a["tasks"]), 2)
        held_pair_idx = int(cl_a["tasks"][1]["pair_idx"])
        self.assertNotEqual(int(cl_a["tasks"][0]["pair_idx"]), held_pair_idx)
        replenish_done = threading.Event()
        spoofed_claims: list[dict[str, Any]] = []
        released_foreign: list[dict[str, Any]] = []

        def spoof_legacy_ignore_only_job_id(url: str, path: str, method: str = "GET", payload: Any = None, tok: Any = None, timeout: float = 30.0) -> Any:
            if path == "/api/tasks/claim" and isinstance(payload, dict) and payload.get("only_job_id") == j_a:
                # Simulate an old Coordinator ignoring only_job_id and returning job-B instead!
                stripped = dict(payload)
                stripped.pop("only_job_id", None)
                spoofed_claims.append(dict(payload))
                return orig_http(url, path, method, stripped, tok, timeout)
            if path == "/api/tasks/release" and isinstance(payload, dict) and payload.get("job_id") == j_b:
                released_foreign.append(dict(payload))
                try:
                    return orig_http(url, path, method, payload, tok, timeout)
                finally:
                    replenish_done.set()
            return orig_http(url, path, method, payload, tok, timeout)

        def staggered_compat_play(**kwargs: Any) -> dict[str, Any]:
            if int(kwargs["pair_idx"]) == held_pair_idx:
                # Keep slot 2 occupied until slot 1 finishes and triggers mid-batch replenish;
                # otherwise both instant mock tasks can land in the same FIRST_COMPLETED batch
                # and complete job-A before fill_slots() ever runs replenish_for_job().
                replenish_done.wait(timeout=5.0)
            return fake_spsa_play(**kwargs)

        mc.http_json = spoof_legacy_ignore_only_job_id  # type: ignore[assignment]
        mt.play_opening_pair = staggered_compat_play  # type: ignore[assignment]
        try:
            w_compat._execute_batch(cl_a["job"], cl_a["tasks"])
        finally:
            replenish_done.set()
            mc.http_json = orig_http  # type: ignore[assignment]
            mt.play_opening_pair = orig_play  # type: ignore[assignment]
        self.assertTrue(spoofed_claims, "mid-batch replenish must issue an only_job_id claim for job-A")
        self.assertTrue(released_foreign, "foreign job returned by legacy Coordinator must be released immediately")
        b_open = self.store.conn.execute(
            "SELECT COUNT(*) AS c FROM task_leases WHERE job_id=? AND state IN ('open', 'expired')", (j_b,)
        ).fetchone()["c"]
        self.assertEqual(b_open, 0, "job-B must have zero leaked open/expired leases after foreign-job release")

        # Dashboard HTML exposes fleet idle banner and SPSA convergence panel markers.
        with urlrequest.urlopen(self.url + "/", timeout=5) as hresp:
            html = hresp.read().decode("utf-8")
            for marker in ("fleet-idle-banner", "spsa-summary-card", "renderSpsaJob", "btn-copy-spsa-cpp"):
                self.assertIn(marker, html)

    def test_webhooks_batch_manifest_followup_errors_and_h0_no_promote(self) -> None:
        """Verify submit-batch NNUE conflict check, real H0_REJECTED no-promotion, follow_up_error isolation, and tournament/cancel webhooks."""
        received: list[dict[str, Any]] = []
        ev_lock = threading.Lock()

        class WebhookHandler(mc.BaseHTTPRequestHandler):
            def do_POST(self) -> None:  # noqa: N802
                ln = int(self.headers.get("Content-Length", "0"))
                body = json.loads(self.rfile.read(ln).decode("utf-8"))
                with ev_lock:
                    received.append(body)
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"ok")

            def log_message(self, format: str, *args: Any) -> None:
                pass

        wh_srv = mc.ThreadingHTTPServer(("127.0.0.1", 0), WebhookHandler)
        wh_url = f"http://127.0.0.1:{wh_srv.server_address[1]}/hook"
        wh_thr = threading.Thread(target=wh_srv.serve_forever, daemon=True)
        wh_thr.start()

        notifier = mc.ClusterNotifier(wh_url, fmt="feishu")
        store_wh = mc.ClusterStore(self.tmp_path / "wh.db", notifier=notifier)
        srv_wh = mc.ClusterHTTPServer(("127.0.0.1", 0), store_wh, self.token)
        url_wh = f"http://127.0.0.1:{srv_wh.server_address[1]}"
        thr_wh = threading.Thread(target=srv_wh.serve_forever, daemon=True)
        thr_wh.start()
        try:
            store_wh.upsert_worker_heartbeat({"worker_id": "w-hook", "name": "hook-node", "slots": 4, "max_threads": 4})

            # 1. submit-batch MUST reject mismatched nnue file vs nnue_sha256 (P2-01).
            w_file = self.tmp_path / "override.bin.lz4"
            w_file.write_bytes(b"actual-new-weight-bytes")
            bad_manifest = self.tmp_path / "bad_nnue.json"
            bad_manifest.write_text(
                json.dumps(
                    {
                        "defaults": {"nnue_sha256": "0" * 64, "mode": "nodes", "nodes": 500},
                        "jobs": [{"kind": "sprt", "base_ref": COMMIT_A, "cand_ref": COMMIT_B, "nnue": str(w_file)}],
                    }
                ),
                encoding="utf-8",
            )
            bad_args = mc.build_parser().parse_args([
                "submit-batch", "--server", url_wh, "--token", self.token,
                "--manifest", str(bad_manifest), "--dry-run",
            ])
            with self.assertRaises(ValueError):
                mc.cmd_submit_batch(bad_args)

            # 2. Submit batch manifest with real H0-capable SPRT ([0, +40], max_pairs=30) + follow_up LTC.
            stc_book = write_tiny_openings(self.tmp_path / "batch_stc.json", 30)
            ltc_book = write_tiny_openings(self.tmp_path / "batch_ltc.json", 10)
            manifest = self.tmp_path / "campaign.json"
            manifest.write_text(
                json.dumps(
                    {
                        "defaults": {"no_nnue": True, "mode": "nodes", "nodes": 500},
                        "jobs": [
                            {
                                "kind": "sprt",
                                "name": "batch-regressing-stc",
                                "preset": "stc",
                                "base_ref": COMMIT_A,
                                "cand_ref": COMMIT_B,
                                "elo0": 0.0,
                                "elo1": 40.0,
                                "min_pairs": 10,
                                "max_pairs": 30,
                                "openings": str(stc_book),
                                "follow_up": {"kind": "sprt", "preset": "ltc", "openings": str(ltc_book), "max_pairs": 4},
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            b_args = mc.build_parser().parse_args([
                "submit-batch", "--server", url_wh, "--token", self.token,
                "--manifest", str(manifest),
            ])
            self.assertEqual(mc.cmd_submit_batch(b_args), 0)

            ov0 = store_wh.get_overview()
            self.assertEqual(len(ov0["jobs"]), 1)
            self.assertEqual(ov0["fleet"]["state"], "QUEUED")
            jid = ov0["jobs"][0]["job_id"]

            # Drive SPRT to ACTUAL H0_REJECTED (not INCONCLUSIVE!) -> MUST NOT spawn follow-up LTC!
            final_st = "running"
            while final_st == "running":
                cl = store_wh.claim_tasks("w-hook", max_tasks=4, max_threads=4, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES)
                if not cl["tasks"]:
                    break
                res_list = [
                    make_git_result(t["task_idx"], t["lease_epoch"], wins=0, draws=0, losses=2, pair_bin=0)
                    for t in cl["tasks"]
                ]
                final_st = store_wh.submit_results("w-hook", jid, res_list)["job_status"]
            self.assertEqual(final_st, "H0_REJECTED")

            ov1 = store_wh.get_overview()
            self.assertEqual(len(ov1["jobs"]), 1, "H0_REJECTED SPRT must NEVER spawn follow-up LTC job")
            self.assertEqual(ov1["fleet"]["state"], "ALL_IDLE")

            # 3. Tournament COMPLETED emits JOB_FINISHED + FLEET_ALL_IDLE webhooks (P2-04).
            with ev_lock:
                before_tour = len(received)
            tjid = store_wh.create_tournament_job(
                {
                    "name": "hook-tour",
                    "no_nnue": True,
                    "mode": "nodes",
                    "nodes": 500,
                    "pairs_per_matchup": 1,
                    "openings": str(stc_book),
                    "participants": [
                        {"label": "A", "ref": COMMIT_A},
                        {"label": "B", "ref": COMMIT_B},
                    ],
                }
            )["job_id"]
            cl_t = store_wh.claim_tasks("w-hook", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES)
            t0 = cl_t["tasks"][0]
            store_wh.submit_results(
                "w-hook",
                tjid,
                [make_git_result(t0["task_idx"], t0["lease_epoch"], wins=1, draws=0, losses=1, pair_bin=2, base_commit=COMMIT_B, cand_commit=COMMIT_A)],
            )

            # 4. Follow-up book disappearing mid-run MUST NOT roll back completed parent job (P2-02).
            ephemeral_ltc = write_tiny_openings(self.tmp_path / "ephemeral_ltc.json", 4)
            s_jid = store_wh.create_spsa_job(
                {
                    "name": "parent-safe-spsa",
                    "engine_ref": COMMIT_A,
                    "no_nnue": True,
                    "openings": str(stc_book),
                    "pairs_per_batch": 1,
                    "total_batches": 1,
                    "params": [{"name": "NNUEValueScale", "initial": 100, "min": 60, "max": 140, "step": 8}],
                    "follow_up": {"kind": "sprt", "preset": "ltc", "openings": str(ephemeral_ltc), "max_pairs": 2},
                }
            )["job_id"]
            ephemeral_ltc.unlink()
            cl_s = store_wh.claim_tasks("w-hook", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES)
            st0 = cl_s["tasks"][0]
            sub_s = store_wh.submit_results(
                "w-hook",
                s_jid,
                [
                    {
                        "task_idx": st0["task_idx"],
                        "lease_epoch": st0["lease_epoch"],
                        "pair_idx": st0["pair_idx"],
                        "matchup_id": 0,
                        "opening_id": st0["opening_id"],
                        "rule": "freestyle",
                        "spsa_pairs": 1,
                        "wins": 2,
                        "draws": 0,
                        "losses": 0,
                        "forfeit": None,
                        "base_sha256": SHA_A,
                        "cand_sha256": SHA_A,
                        "base_source": f"git:{COMMIT_A}",
                        "cand_source": f"git:{COMMIT_A}",
                        "base_nnue_mode": "classical",
                        "cand_nnue_mode": "classical",
                    }
                ],
            )
            self.assertEqual(sub_s["job_status"], "COMPLETED")
            s_det = store_wh.get_job_detail(s_jid)
            self.assertEqual(s_det["status"], "COMPLETED")
            self.assertIn("follow_up_error", s_det["spsa"])

            # Wait for async webhook delivery of all events (H0 + idle + tour + idle + follow_up_failed + spsa + idle).
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                with ev_lock:
                    if len(received) >= 7:
                        break
                time.sleep(0.05)
            with ev_lock:
                all_text = "\n".join(json.dumps(x, ensure_ascii=False) for x in received)
                self.assertGreaterEqual(len(received), 4)
                self.assertEqual(received[0].get("msg_type"), "text")
            self.assertIn("H0_REJECTED", all_text)
            self.assertIn("hook-tour", all_text)
            self.assertIn("全部队列任务已完成", all_text)
            self.assertIn("自动晋级失败", all_text)
        finally:
            srv_wh.shutdown()
            srv_wh.server_close()
            store_wh.close()
            notifier.close()
            wh_srv.shutdown()
            wh_srv.server_close()

    def test_win_adjudication_capability_gating_followup_and_anomalies(self):
        # 1. Worker capability gating: job with win_adjudication requires 'win_adjudication' worker capability.
        jid = self.store.create_sprt_job(
            {
                "name": "win-adj-gating",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": 100,
                "no_nnue": True,
                "max_pairs": 1,
                "min_pairs": 1,
                "elo0": 0.0,
                "elo1": 4.0,
                "openings": str(self.book),
                "win_adjudication": dict(mt.DEFAULT_WIN_ADJUDICATION),
                "follow_up": {
                    "kind": "sprt",
                    "preset": "ltc",
                    "mode": "nodes",
                    "nodes": 200,
                    "max_pairs": 1,
                    "openings": str(self.book),
                },
            }
        )["job_id"]
        det = self.store.get_job_detail(jid)
        self.assertEqual(det["config"]["win_adjudication"], mt.DEFAULT_WIN_ADJUDICATION)
        self.assertIn("proven mate", det["win_label"])

        legacy_caps = tuple(c for c in mc.WORKER_CAPABILITIES if c != "win_adjudication")
        self.assertEqual(
            self.store.claim_tasks("w-legacy", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=legacy_caps)["tasks"],
            [],
        )
        claimed = self.store.claim_tasks(
            "w-modern", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        self.assertEqual(claimed["job"]["job_id"], jid)
        t0 = claimed["tasks"][0]

        # 2. R1-P1-02: Submitting without matching win_adjudication is rejected by submit_results
        #    AND blocked at the SQLite trigger level (protecting against Coordinator rollback!).
        base_res = {
            "task_idx": t0["task_idx"],
            "lease_epoch": t0["lease_epoch"],
            "pair_idx": t0["pair_idx"],
            "matchup_id": 0,
            "opening_id": t0["opening_id"],
            "rule": "freestyle",
            "pair_bin": 4,
            "wins": 2,
            "draws": 0,
            "losses": 0,
            "plies_a": 42,  # even ply where Black wins via win_adjudicated_mate
            "plies_b": 51,  # odd ply where White wins via win_adjudicated_score
            "end_a": "win_adjudicated_mate",
            "end_b": "win_adjudicated_score",
            "winner_a": "black",
            "winner_b": "white",
            "forfeit": None,
            "base_sha256": SHA_A,
            "cand_sha256": SHA_B,
            "base_source": f"git:{COMMIT_A}",
            "cand_source": f"git:{COMMIT_B}",
            "base_nnue_mode": "classical",
            "cand_nnue_mode": "classical",
        }
        with self.assertRaisesRegex(ValueError, "win_adjudication"):
            self.store.submit_results("w-modern", jid, [dict(base_res)])
        with self.assertRaisesRegex(ValueError, "win_adjudication"):
            self.store.submit_results(
                "w-modern",
                jid,
                [{**base_res, "win_adjudication": {**mt.DEFAULT_WIN_ADJUDICATION, "min_cp": 800}}],
            )
        with self.assertRaises(sqlite3.IntegrityError):
            self.store.conn.execute(
                "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=?",
                (json.dumps(base_res), jid, t0["task_idx"]),
            )

        sub = self.store.submit_results(
            "w-modern",
            jid,
            [{**base_res, "win_adjudication": dict(mt.DEFAULT_WIN_ADJUDICATION)}],
        )
        self.assertEqual(sub["accepted"], 1)

        # 3. R1-P3-01: 50-pair color_asymmetry anomaly detection uses winner_a/winner_b for win_adjudicated_* ends
        #    (even when Black wins on even ply & White loses on odd ply!), AND SPRT -> LTC propagates custom win_adj.
        custom_win_adj = {**mt.DEFAULT_WIN_ADJUDICATION, "min_cp": 1690}
        book50 = write_tiny_openings(self.tmp_path / "win_adj_50.json", 50)
        jid50 = self.store.create_sprt_job(
            {
                "name": "win-adj-asym-and-followup",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": 100,
                "no_nnue": True,
                "max_pairs": 50,
                "min_pairs": 50,
                "elo0": 0.0,
                "elo1": 40.0,
                "openings": str(book50),
                "win_adjudication": dict(custom_win_adj),
                "follow_up": {
                    "kind": "sprt",
                    "preset": "ltc",
                    "mode": "nodes",
                    "nodes": 200,
                    "max_pairs": 4,
                    "openings": str(self.book),
                },
            }
        )["job_id"]
        # Submit 50 pairs where Black wins BOTH games (pair_bin=2 WL, cand wins 100% as Black & 0% as White).
        done50 = 0
        while done50 < 50:
            cl50 = self.store.claim_tasks(
                "w-modern", max_tasks=10, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES
            )
            if not cl50["tasks"] or cl50["job"]["job_id"] != jid50:
                break
            batch = []
            for tk in cl50["tasks"]:
                batch.append(
                    {
                        "task_idx": tk["task_idx"],
                        "lease_epoch": tk["lease_epoch"],
                        "pair_idx": tk["pair_idx"],
                        "matchup_id": 0,
                        "opening_id": tk["opening_id"],
                        "rule": "freestyle",
                        "pair_bin": 2,
                        "wins": 1,
                        "draws": 0,
                        "losses": 1,
                        "plies_a": 42,  # even ply, Black wins via win_adjudicated_mate
                        "plies_b": 44,  # even ply, Black wins via win_adjudicated_score
                        "end_a": "win_adjudicated_mate",
                        "end_b": "win_adjudicated_score",
                        "winner_a": "black",
                        "winner_b": "black",
                        "win_adjudication": dict(custom_win_adj),
                        "forfeit": None,
                        "base_sha256": SHA_A,
                        "cand_sha256": SHA_B,
                        "base_source": f"git:{COMMIT_A}",
                        "cand_source": f"git:{COMMIT_B}",
                        "base_nnue_mode": "classical",
                        "cand_nnue_mode": "classical",
                    }
                )
            self.store.submit_results("w-modern", jid50, batch)
            done50 += len(batch)
        det50 = self.store.get_job_detail(jid50)
        warn_codes = {w["code"] for w in det50["anomalies"]["warnings"]}
        self.assertIn("color_asymmetry", warn_codes, det50["anomalies"])

        # Drive a small SPRT to H1_ACCEPTED with custom win_adjudication -> auto-spawned LTC inherits exact custom config.
        jid_h1 = self.store.create_sprt_job(
            {
                "name": "win-adj-sprt-to-ltc",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "nodes",
                "nodes": 100,
                "no_nnue": True,
                "max_pairs": 40,
                "min_pairs": 4,
                "elo0": 0.0,
                "elo1": 80.0,
                "openings": str(book50),
                "win_adjudication": dict(custom_win_adj),
                "follow_up": {
                    "kind": "sprt",
                    "preset": "ltc",
                    "mode": "nodes",
                    "nodes": 200,
                    "max_pairs": 4,
                    "openings": str(self.book),
                },
            }
        )["job_id"]
        st_h1 = "running"
        while st_h1 == "running":
            cl_h = self.store.claim_tasks(
                "w-modern", max_tasks=4, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES
            )
            if not cl_h["tasks"] or cl_h["job"]["job_id"] != jid_h1:
                break
            st_h1 = self.store.submit_results(
                "w-modern",
                jid_h1,
                [
                    {
                        "task_idx": tk["task_idx"],
                        "lease_epoch": tk["lease_epoch"],
                        "pair_idx": tk["pair_idx"],
                        "matchup_id": 0,
                        "opening_id": tk["opening_id"],
                        "rule": "freestyle",
                        "pair_bin": 4,
                        "wins": 2,
                        "draws": 0,
                        "losses": 0,
                        "plies_a": 42,
                        "plies_b": 43,
                        "end_a": "win_adjudicated_mate",
                        "end_b": "win_adjudicated_score",
                        "winner_a": "black",
                        "winner_b": "white",
                        "win_adjudication": dict(custom_win_adj),
                        "forfeit": None,
                        "base_sha256": SHA_A,
                        "cand_sha256": SHA_B,
                        "base_source": f"git:{COMMIT_A}",
                        "cand_source": f"git:{COMMIT_B}",
                        "base_nnue_mode": "classical",
                        "cand_nnue_mode": "classical",
                    }
                    for tk in cl_h["tasks"]
                ],
            )["job_status"]
        self.assertEqual(st_h1, "H1_ACCEPTED")
        ltc_child_id = self.store.get_job_detail(jid_h1)["spawned_job_id"]
        self.assertIsNotNone(ltc_child_id)
        self.assertEqual(self.store.get_job_detail(ltc_child_id)["config"]["win_adjudication"], custom_win_adj)

        # 4. SPSA job with win_adjudication -> auto-STC propagates win_adjudication to spawned child.
        s_jid = self.store.create_spsa_job(
            {
                "name": "spsa-win-adj",
                "engine_ref": COMMIT_A,
                "mode": "nodes",
                "nodes": 100,
                "no_nnue": True,
                "params": [{"name": "RazorBase", "initial": 43, "min": 10, "max": 100, "step": 5}],
                "pairs_per_batch": 1,
                "total_batches": 1,
                "openings": str(self.book),
                "win_adjudication": dict(mt.DEFAULT_WIN_ADJUDICATION),
                "follow_up": {
                    "kind": "sprt",
                    "preset": "stc",
                    "mode": "nodes",
                    "nodes": 100,
                    "max_pairs": 1,
                    "openings": str(self.book),
                },
            }
        )["job_id"]
        # Cancel ltc_child_id so w-modern claims s_jid next.
        self.store.cancel_job(ltc_child_id)
        cl_s = self.store.claim_tasks(
            "w-modern", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=mc.WORKER_CAPABILITIES
        )
        self.assertEqual(cl_s["job"]["job_id"], s_jid)
        st0 = cl_s["tasks"][0]
        sub_s = self.store.submit_results(
            "w-modern",
            s_jid,
            [
                {
                    "task_idx": st0["task_idx"],
                    "lease_epoch": st0["lease_epoch"],
                    "pair_idx": st0["pair_idx"],
                    "matchup_id": 0,
                    "opening_id": st0["opening_id"],
                    "rule": "freestyle",
                    "spsa_pairs": 1,
                    "wins": 2,
                    "draws": 0,
                    "losses": 0,
                    "win_adjudication": dict(mt.DEFAULT_WIN_ADJUDICATION),
                    "forfeit": None,
                    "base_sha256": SHA_A,
                    "cand_sha256": SHA_A,
                    "base_source": f"git:{COMMIT_A}",
                    "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical",
                    "cand_nnue_mode": "classical",
                }
            ],
        )
        self.assertEqual(sub_s["job_status"], "COMPLETED")
        child_id = self.store.get_job_detail(s_jid)["spawned_job_id"]
        self.assertIsNotNone(child_id)
        child_det = self.store.get_job_detail(child_id)
        self.assertEqual(child_det["config"]["win_adjudication"], mt.DEFAULT_WIN_ADJUDICATION)

    def test_uho_openings_resolution_and_spsa_held_out_blocking(self) -> None:
        self.assertEqual(mc.resolve_openings_file("stc_uho", "freestyle"), mt.DEFAULT_UHO_STC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("ltc_uho", "freestyle"), mt.DEFAULT_UHO_LTC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("stc_uho_freestyle", "freestyle"), mt.DEFAULT_UHO_STC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("ltc_uho_freestyle", "freestyle"), mt.DEFAULT_UHO_LTC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("stc_uho", "renju"), mt.DEFAULT_UHO_RENJU_STC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("ltc_uho", "renju"), mt.DEFAULT_UHO_RENJU_LTC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("stc_uho_renju", "renju"), mt.DEFAULT_UHO_RENJU_STC_OPENINGS)
        self.assertEqual(mc.resolve_openings_file("ltc_uho_renju", "renju"), mt.DEFAULT_UHO_RENJU_LTC_OPENINGS)

        # Held-out UHO LTC aliases and paths must be rejected for SPSA.
        for spec, path, rule in (
            ("ltc_uho", mt.DEFAULT_UHO_LTC_OPENINGS, "freestyle"),
            ("ltc_uho_freestyle", mt.DEFAULT_UHO_LTC_OPENINGS, "freestyle"),
            ("ltc_uho", mt.DEFAULT_UHO_RENJU_LTC_OPENINGS, "renju"),
            ("ltc_uho_renju", mt.DEFAULT_UHO_RENJU_LTC_OPENINGS, "renju"),
        ):
            with self.assertRaises(ValueError):
                mc.validate_spsa_openings_not_held_out(spec, path, rule)

        # Renamed file containing a D4-rotated opening from held-out UHO LTC must also be blocked.
        for held_book, rule in (
            (mt.DEFAULT_UHO_LTC_OPENINGS, "freestyle"),
            (mt.DEFAULT_UHO_RENJU_LTC_OPENINGS, "renju"),
        ):
            first_moves = json.loads(held_book.read_text(encoding="utf-8"))["openings"][0]["moves"]
            rotated = [f"{14 - int(m.split(',')[1])},{int(m.split(',')[0])}" for m in first_moves]
            smuggled = self.tmp_path / f"smuggled_{rule}.json"
            smuggled.write_text(
                json.dumps({"rule": rule, "openings": [{"id": "s1", "moves": rotated}]}),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                mc.validate_spsa_openings_not_held_out(str(smuggled), smuggled, rule)

        # Official STC UHO books must be accepted for SPSA.
        mc.validate_spsa_openings_not_held_out("stc_uho", mt.DEFAULT_UHO_STC_OPENINGS, "freestyle")
        mc.validate_spsa_openings_not_held_out("stc_uho", mt.DEFAULT_UHO_RENJU_STC_OPENINGS, "renju")

    def test_delete_job_api_safety_cleanup_cli_and_dashboard(self) -> None:
        # 1. Create an SPRT job (starts queued), claim 1 pair (running + 1 done + 1 leased), and a second queued SPRT job
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-del-job",
                "name": "epyc-del-job",
                "platform": "Linux",
                "arch": "x86_64",
                "cpu_count": 16,
                "max_threads": 8,
                "slots": 8,
            }
        )
        jid_sprt = self.store.create_sprt_job(
            {
                "name": "sprt-to-delete",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 6,
                "batch_size": 2,
                "no_nnue": True,
                "lease_ttl_s": 600.0,
            }
        )["job_id"]
        jid_queued = self.store.create_sprt_job(
            {
                "name": "sprt-still-queued",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 1,
                "no_nnue": True,
                "priority": -1,
            }
        )["job_id"]

        # Auth required for DELETE /api/jobs/<id> and POST /api/jobs/<id>/delete
        with self.assertRaises(mc.HTTPClientError) as ctx_401_d:
            mc.http_json(self.url, f"/api/jobs/{jid_queued}", "DELETE", None, token="wrong")
        self.assertEqual(ctx_401_d.exception.status_code, 401)
        with self.assertRaises(mc.HTTPClientError) as ctx_401_p:
            mc.http_json(self.url, f"/api/jobs/{jid_queued}/delete", "POST", {}, token="wrong")
        self.assertEqual(ctx_401_p.exception.status_code, 401)

        # Queued job cannot be deleted (409 Conflict)
        with self.assertRaises(mc.HTTPClientError) as ctx_q:
            mc.http_json(self.url, f"/api/jobs/{jid_queued}", "DELETE", None, token=self.token)
        self.assertEqual(ctx_q.exception.status_code, 409)

        # Claim 2 tasks on jid_sprt, submit 1 result (creates job_trajectory + task_leases + done task)
        c = self.store.claim_tasks("w-del-job", max_tasks=2, max_threads=1)
        self.assertEqual(c["job"]["job_id"], jid_sprt)
        self.assertEqual(len(c["tasks"]), 2)
        t0 = c["tasks"][0]
        self.store.submit_results(
            "w-del-job", jid_sprt, [make_git_result(t0["task_idx"], t0["lease_epoch"])]
        )
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-del-job",
                "name": "epyc-del-job",
                "current_job_id": jid_sprt,
                "busy_slots": 1,
                "slots": 8,
            }
        )

        ov = mc.http_json(self.url, "/api/overview")
        jobs_by_id = {j["job_id"]: j for j in ov["jobs"]}
        self.assertFalse(jobs_by_id[jid_sprt]["deletable"])
        self.assertFalse(jobs_by_id[jid_queued]["deletable"])
        self.assertEqual(ov["stats"]["total_pairs_done"], 1)

        # Running job cannot be deleted via DELETE or POST /delete (409 Conflict)
        with self.assertRaises(mc.HTTPClientError) as ctx_run:
            mc.http_json(self.url, f"/api/jobs/{jid_sprt}", "DELETE", None, token=self.token)
        self.assertEqual(ctx_run.exception.status_code, 409)
        with self.assertRaises(mc.HTTPClientError) as ctx_run_p:
            mc.http_json(self.url, f"/api/jobs/{jid_sprt}/delete", "POST", {}, token=self.token)
        self.assertEqual(ctx_run_p.exception.status_code, 409)

        # Draining job cannot be deleted (409 Conflict)
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE jobs SET status='draining', draining_since=? WHERE job_id=?",
                (time.time(), jid_sprt),
            )
        with self.assertRaises(mc.HTTPClientError) as ctx_drain:
            mc.http_json(self.url, f"/api/jobs/{jid_sprt}", "DELETE", None, token=self.token)
        self.assertEqual(ctx_drain.exception.status_code, 409)

        # Unknown job and malformed nested paths return 404
        with self.assertRaises(mc.HTTPClientError) as ctx_404:
            mc.http_json(self.url, "/api/jobs/no-such-job", "DELETE", None, token=self.token)
        self.assertEqual(ctx_404.exception.status_code, 404)
        with self.assertRaises(mc.HTTPClientError) as ctx_404_nested:
            mc.http_json(self.url, "/api/jobs/bad/nested", "DELETE", None, token=self.token)
        self.assertEqual(ctx_404_nested.exception.status_code, 404)

        # Cancel jid_sprt -> becomes deletable, then verify defensive active-lease guard
        self.store.cancel_job(jid_sprt)
        self.assertTrue(self.store.get_job_detail(jid_sprt)["deletable"])
        now = time.time()
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET state='leased', lease_worker='w-del-job', lease_expires_at=? "
                "WHERE job_id=? AND task_idx=1",
                (now + 600.0, jid_sprt),
            )
        self.assertFalse(self.store.get_job_detail(jid_sprt)["deletable"])
        with self.assertRaises(mc.HTTPClientError) as ctx_leased:
            mc.http_json(self.url, f"/api/jobs/{jid_sprt}", "DELETE", None, token=self.token)
        self.assertEqual(ctx_leased.exception.status_code, 409)
        # Once the stale lease expires, delete_job reclaims it and deletes cleanly
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at=? WHERE job_id=? AND task_idx=1",
                (now - 10.0, jid_sprt),
            )

        res_del = mc.http_json(self.url, f"/api/jobs/{jid_sprt}", "DELETE", None, token=self.token)
        self.assertTrue(res_del["deleted"])
        self.assertEqual(res_del["job_id"], jid_sprt)
        self.assertEqual(res_del["status"], "CANCELLED")

        # Verify all dependent tables and worker.current_job_id were cleaned up
        for tbl in ("jobs", "tasks", "job_trajectory", "task_leases", "spsa_updates"):
            cnt = int(
                self.store.conn.execute(
                    f"SELECT COUNT(*) AS c FROM {tbl} WHERE job_id=?", (jid_sprt,)
                ).fetchone()["c"]
            )
            self.assertEqual(cnt, 0, f"table {tbl} still contains rows for deleted job")
        w_cur = self.store.conn.execute(
            "SELECT current_job_id FROM workers WHERE worker_id='w-del-job'"
        ).fetchone()["current_job_id"]
        self.assertIsNone(w_cur)

        # Repeating DELETE returns 404
        with self.assertRaises(mc.HTTPClientError) as ctx_404_again:
            mc.http_json(self.url, f"/api/jobs/{jid_sprt}", "DELETE", None, token=self.token)
        self.assertEqual(ctx_404_again.exception.status_code, 404)

        # 2. Complete an SPSA job (populates spsa_updates), cancel remaining queued job, delete both
        self.store.cancel_job(jid_queued)
        jid_spsa = self.store.create_spsa_job(
            {
                "name": "spsa-to-delete",
                "engine_ref": COMMIT_A,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(self.book),
                "no_nnue": True,
                "pairs_per_batch": 1,
                "total_batches": 1,
                "params": [{"name": "RazorBase", "initial": 150, "min": 50, "max": 300, "step": 10}],
            }
        )["job_id"]
        cs = self.store.claim_tasks(
            "w-del-job", max_tasks=1, max_threads=1, worker_capabilities=["async_spsa"]
        )
        st0 = cs["tasks"][0]
        self.store.submit_results(
            "w-del-job",
            jid_spsa,
            [
                {
                    "task_idx": st0["task_idx"],
                    "lease_epoch": st0["lease_epoch"],
                    "pair_idx": st0["pair_idx"],
                    "matchup_id": 0,
                    "opening_id": st0["opening_id"],
                    "rule": "freestyle",
                    "spsa_pairs": 1,
                    "wins": 1,
                    "draws": 1,
                    "losses": 0,
                    "forfeit": None,
                    "base_sha256": SHA_A,
                    "cand_sha256": SHA_A,
                    "base_source": f"git:{COMMIT_A}",
                    "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical",
                    "cand_nnue_mode": "classical",
                }
            ],
        )
        self.assertEqual(self.store.get_job_detail(jid_spsa)["status"], "COMPLETED")
        self.assertGreater(
            int(
                self.store.conn.execute(
                    "SELECT COUNT(*) AS c FROM spsa_updates WHERE job_id=?", (jid_spsa,)
                ).fetchone()["c"]
            ),
            0,
        )

        # Delete SPSA job via POST /api/jobs/<id>/delete
        res_spsa_del = mc.http_json(
            self.url, f"/api/jobs/{jid_spsa}/delete", "POST", {}, token=self.token
        )
        self.assertTrue(res_spsa_del["deleted"])
        self.assertEqual(
            int(
                self.store.conn.execute(
                    "SELECT COUNT(*) AS c FROM spsa_updates WHERE job_id=?", (jid_spsa,)
                ).fetchone()["c"]
            ),
            0,
        )

        # Delete last remaining job via CLI `delete-job` -> fleet_idle_since cleared & overview empty
        p = mc.build_parser()
        args_del = p.parse_args(
            ["delete-job", "--server", self.url, "--token", self.token, "--job-id", jid_queued]
        )
        self.assertEqual(args_del.job_id, jid_queued)
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = args_del.func(args_del)
        self.assertEqual(rc, 0)
        cli_out = json.loads(buf.getvalue())
        self.assertTrue(cli_out["deleted"])
        self.assertEqual(cli_out["job_id"], jid_queued)

        ov_empty = mc.http_json(self.url, "/api/overview")
        self.assertEqual(ov_empty["jobs"], [])
        self.assertEqual(ov_empty["stats"]["total_pairs_done"], 0)
        self.assertIsNone(ov_empty["fleet"]["idle_since"])

        # Dashboard HTML exposes delete-job button and safe row click filtering
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn("data-del-job", html)
        self.assertIn("/api/jobs/${encodeURIComponent(jid)}", html)
        self.assertIn("ev.target.closest('button')", html)

    def test_delete_job_tombstone_exact_id_heartbeat_and_pipeline_links(self) -> None:
        # P1-01: Deleted job_id is tombstoned persistently and cannot be reused by SPRT / SPSA / Tournament
        fixed_id = "fixed-nightly-exp-01"
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-tomb",
                "name": "epyc-tomb",
                "platform": "Linux",
                "arch": "x86_64",
                "cpu_count": 8,
                "max_threads": 4,
                "slots": 4,
            }
        )
        self.store.create_sprt_job(
            {
                "job_id": fixed_id,
                "name": "fixed-id-sprt",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 4,
                "batch_size": 1,
                "no_nnue": True,
            }
        )
        c = self.store.claim_tasks("w-tomb", max_tasks=1, max_threads=1)
        t0 = c["tasks"][0]
        self.store.cancel_job(fixed_id)
        del_res = mc.http_json(self.url, f"/api/jobs/{fixed_id}", "DELETE", None, token=self.token)
        self.assertTrue(del_res["deleted"])

        # Reusing the deleted job_id MUST fail with 409 Conflict across all 3 job kinds
        for reuse_payload in (
            {
                "kind": "sprt",
                "job_id": fixed_id,
                "name": "reuse-sprt",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(self.book),
                "max_pairs": 2,
                "no_nnue": True,
            },
            {
                "kind": "spsa",
                "job_id": fixed_id,
                "name": "reuse-spsa",
                "engine_ref": COMMIT_A,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(self.book),
                "no_nnue": True,
                "pairs_per_batch": 1,
                "total_batches": 1,
                "params": [{"name": "RazorBase", "initial": 150, "min": 50, "max": 300, "step": 10}],
            },
            {
                "kind": "tournament",
                "job_id": fixed_id,
                "name": "reuse-tour",
                "format": "round-robin",
                "mode": "movetime",
                "openings": str(self.book),
                "pairs_per_matchup": 1,
                "no_nnue": True,
                "participants": [
                    {"label": "A", "ref": COMMIT_A},
                    {"label": "B", "ref": COMMIT_B},
                ],
            },
        ):
            with self.assertRaises(mc.HTTPClientError) as ctx_reuse:
                mc.http_json(self.url, "/api/jobs", "POST", reuse_payload, token=self.token)
            self.assertEqual(ctx_reuse.exception.status_code, 409)
            self.assertIn("previously deleted", ctx_reuse.exception.body)

        # DB-level trigger also blocks raw INSERT INTO jobs with a tombstoned ID
        with self.assertRaises(sqlite3.IntegrityError):
            with self.store._tx():
                self.store.conn.execute(
                    "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, "
                    "created_at, config_json, summary_json) VALUES (?, 'raw', 'sprt', 'queued', 0, 1, 0, '{}', '{}')",
                    (fixed_id,),
                )

        # Late submit for the deleted job returns 404 (cannot pollute any new job)
        with self.assertRaises(mc.HTTPClientError) as ctx_late:
            mc.http_json(
                self.url,
                "/api/tasks/submit",
                "POST",
                {
                    "worker_id": "w-tomb",
                    "job_id": fixed_id,
                    "results": [make_git_result(t0["task_idx"], t0["lease_epoch"])],
                },
                token=self.token,
            )
        self.assertEqual(ctx_late.exception.status_code, 404)

        # P3-01: Late heartbeat still sends cancel_jobs=[fixed_id] without re-persisting deleted current_job_id
        hb_resp = mc.http_json(
            self.url,
            "/api/workers/heartbeat",
            "POST",
            {
                "worker_id": "w-tomb",
                "name": "epyc-tomb",
                "current_job_id": fixed_id,
                "busy_slots": 1,
                "slots": 4,
            },
            token=self.token,
        )
        self.assertIn(fixed_id, hb_resp["cancel_jobs"])
        w_cur = self.store.conn.execute(
            "SELECT current_job_id FROM workers WHERE worker_id='w-tomb'"
        ).fetchone()["current_job_id"]
        self.assertIsNone(w_cur)
        ov_hb = mc.http_json(self.url, "/api/overview")
        w_ov = next(w for w in ov_hb["workers"] if w["worker_id"] == "w-tomb")
        self.assertIsNone(w_ov["current_job_id"])

        # P2-01: Exact job_id matching (trailing space does NOT strip and delete sibling 'nightly')
        for jid_ws in ("nightly", "nightly "):
            self.store.create_sprt_job(
                {
                    "job_id": jid_ws,
                    "name": f"job-{repr(jid_ws)}",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                    "no_nnue": True,
                }
            )
            self.store.cancel_job(jid_ws)
        del_ws = mc.http_json(self.url, "/api/jobs/nightly%20", "DELETE", None, token=self.token)
        self.assertEqual(del_ws["job_id"], "nightly ")
        self.assertEqual(self.store.get_job_detail("nightly")["job_id"], "nightly")
        with self.assertRaises(mc.JobNotFoundError):
            self.store.get_job_detail("nightly ")

        # P3-02: Deleting pipeline parent/child marks parent_job_exists/spawned_job_exists as False
        spsa_parent = self.store.create_spsa_job(
            {
                "name": "spsa-parent-del",
                "engine_ref": COMMIT_A,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(self.book),
                "no_nnue": True,
                "pairs_per_batch": 1,
                "total_batches": 1,
                "params": [{"name": "RazorBase", "initial": 150, "min": 50, "max": 300, "step": 10}],
                "follow_up": {
                    "kind": "sprt",
                    "preset": "stc",
                    "mode": "movetime",
                    "movetime": 50,
                    "openings": str(self.book),
                    "max_pairs": 2,
                },
            }
        )["job_id"]
        cs = self.store.claim_tasks(
            "w-tomb", max_tasks=1, max_threads=1, worker_capabilities=["async_spsa"]
        )
        st0 = cs["tasks"][0]
        self.store.submit_results(
            "w-tomb",
            spsa_parent,
            [
                {
                    "task_idx": st0["task_idx"],
                    "lease_epoch": st0["lease_epoch"],
                    "pair_idx": st0["pair_idx"],
                    "matchup_id": 0,
                    "opening_id": st0["opening_id"],
                    "rule": "freestyle",
                    "spsa_pairs": 1,
                    "wins": 2,
                    "draws": 0,
                    "losses": 0,
                    "forfeit": None,
                    "base_sha256": SHA_A,
                    "cand_sha256": SHA_A,
                    "base_source": f"git:{COMMIT_A}",
                    "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical",
                    "cand_nnue_mode": "classical",
                }
            ],
        )
        parent_det = self.store.get_job_detail(spsa_parent)
        child_id = parent_det["spawned_job_id"]
        self.assertIsNotNone(child_id)
        self.assertTrue(parent_det["spawned_job_exists"])
        self.assertTrue(self.store.get_job_detail(child_id)["parent_job_exists"])

        # Delete parent -> child retains provenance parent_job_id with parent_job_exists=False
        mc.http_json(self.url, f"/api/jobs/{spsa_parent}", "DELETE", None, token=self.token)
        child_det_after = self.store.get_job_detail(child_id)
        self.assertEqual(child_det_after["parent_job_id"], spsa_parent)
        self.assertFalse(child_det_after["parent_job_exists"])
        html = mc.DASHBOARD_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn("parent_job_exists === false", html)
        self.assertIn("spawned_job_exists === false", html)

    def test_spsa_orthogonal_groups_and_scope_guards(self) -> None:
        """SearchParams catalog exposes orthogonal tuneGroup/tuneScope and blocks fixed/inactive SPSA picks."""
        catalog = mc.load_tunable_params_from_source(REPO_ROOT, rule="freestyle")
        self.assertEqual(len(catalog), 63)
        by_name = {p["name"]: p for p in catalog}
        self.assertEqual(by_name["MoveOverhead"]["scope"], "fixed")
        for removed in (
            "NNUEPruning",
            "NNUERazorScale",
            "NNUEFutilityScale",
            "NNUEMoveCountScale",
            "NNUEPolicyMinDepth",
        ):
            self.assertNotIn(removed, by_name)
        self.assertEqual(by_name["PolicySelfWeight"]["scope"], "classical")
        self.assertEqual(by_name["PolicyPruneBias"]["group"], "policy_lmr")
        self.assertEqual(by_name["PolicyPruneBias"]["scope"], "nnue")

        # Per-rule defaults load explicitly for Standard and Renju without cross-rule leakage.
        std_by_name = {p["name"]: p for p in mc.load_tunable_params_from_source(REPO_ROOT, rule="standard")}
        rj_by_name = {p["name"]: p for p in mc.load_tunable_params_from_source(REPO_ROOT, rule="renju")}
        self.assertEqual(std_by_name["NNUEValueScale"]["default"], 95)
        self.assertEqual(std_by_name["PolicyPruneMaxDepth"]["default"], 16)
        self.assertEqual(rj_by_name["NNUEValueScale"]["default"], 94)
        self.assertEqual(rj_by_name["FutilityTtSlope"]["default"], 45)
        self.assertEqual(rj_by_name["LMPDepthCoeff"]["default"], 12)
        self.assertEqual(rj_by_name["PolicyPruneBias"]["default"], 351)
        self.assertEqual(rj_by_name["PolicyPruneMaxDepth"]["default"], 16)

        # Orthogonal groups resolve to exact expected sets.
        g_policy = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="policy_lmr")
        self.assertEqual(
            {p["name"] for p in g_policy},
            {
                "PolicyLmrBias",
                "PolicyLmrScale",
                "PolicyLmrMax",
                "PolicyLmr2dSlope",
                "PolicyLmrMaxSlope",
                "PolicyLmrTtPv",
                "PolicyLmrCutNode",
                "PolicyLmrNotImproving",
                "PolicyLmrGivesThreat",
                "PolicyLmrUselessDefend",
                "PolicyPruneMaxDepth",
                "PolicyPruneBias",
                "PolicyPruneSlope",
            },
        )
        g_fwd = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="forward_pruning")
        self.assertEqual(len(g_fwd), 10)
        g_sing = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="singular")
        self.assertEqual(
            {p["name"] for p in g_sing},
            {
                "SingularMinDepth",
                "SingularTtDepthMargin",
                "SingularBetaSlope",
                "SingularDepthPct",
                "SingularDoubleExtMargin",
            },
        )
        g_ord = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="ordering")
        self.assertEqual(len(g_ord), 11)
        self.assertNotIn("PolicySelfWeight", {p["name"] for p in g_ord})
        g_time = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="time", mode="clock")
        self.assertEqual(len(g_time), 10)
        self.assertNotIn("MoveOverhead", {p["name"] for p in g_time})

        # Legacy --category all excludes fixed, classical-only (under NNUE), and clock-only (under movetime/nodes).
        cat_all_clock = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", category="all", no_nnue=False, mode="clock")
        self.assertEqual(len(cat_all_clock), 60)
        cat_all_mt = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", category="all", no_nnue=False, mode="movetime")
        cat_all_names = {p["name"] for p in cat_all_mt}
        self.assertEqual(len(cat_all_names), 50)
        for excluded in (
            "MoveOverhead",
            "PolicySelfWeight",
            "PolicyOppWeight",
            "TimeMovesToGo",
            "TimeOptimumPct",
            "TimeMaximumPct",
            "TimeIterStopPct",
        ):
            self.assertNotIn(excluded, cat_all_names)

        # Explicit fixed / removed / wrong-mode / non-clock / NNUEPolicyWeight=0 selections fail fast.
        for bad_kwargs in (
            {"params_csv": "MoveOverhead"},
            {"params_csv": "NNUEPruning"},
            {"params_csv": "PolicySelfWeight", "no_nnue": False},
            {"params_csv": "TimeMovesToGo", "mode": "movetime"},
            {"group": "fixed"},
            {"group": "time", "mode": "movetime"},
            {"group": "time", "mode": "nodes"},
            {"category": "time", "mode": "movetime"},
            {"group": "classical", "no_nnue": False},
            {"group": "policy_lmr", "no_nnue": True},
            {"group": "policy_lmr", "base_opts": {"NNUEPolicyWeight": 0}},
            {"group": "policy_lmr", "category": "pruning"},
        ):
            with self.subTest(bad_kwargs=bad_kwargs), self.assertRaises(ValueError):
                mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", **bad_kwargs)

        # Legacy 7-field search_params.h keeps --category working but rejects --group cleanly (P2-01).
        legacy_repo = self.tmp_path / "legacy_repo"
        (legacy_repo / "src").mkdir(parents=True, exist_ok=True)
        (legacy_repo / "src" / "search_params.h").write_text(
            'inline constexpr std::array<TuneParamDesc, 2> TUNE_PARAM_DESCS{{\n'
            '  {"MoveOverhead", 10, 0, 500, 5, &SearchParams::moveOverhead, "time"},\n'
            '  {"TimeMovesToGo", 20, 6, 60, 2, &SearchParams::timeMovesToGo, "time"},\n'
            '}};\n',
            encoding="utf-8",
        )
        self.assertEqual(len(mc._resolve_spsa_cli_params(legacy_repo, "freestyle", category="time", mode="clock")), 2)
        with self.assertRaises(ValueError) as leg_ctx:
            mc._resolve_spsa_cli_params(legacy_repo, "freestyle", group="time", mode="clock")
        self.assertIn("tuneGroup/tuneScope", str(leg_ctx.exception))

        # Classical-only group works when --no-nnue is enabled.
        g_cls = mc._resolve_spsa_cli_params(REPO_ROOT, "freestyle", group="classical", no_nnue=True)
        self.assertEqual({p["name"] for p in g_cls}, {"PolicySelfWeight", "PolicyOppWeight"})

        # Explicit --param-spec escape hatch still allows deliberate ablation specs.
        ablation = mc._resolve_spsa_cli_params(
            REPO_ROOT, "freestyle", param_specs=["PolicySelfWeight=83:0:400:10"]
        )
        self.assertEqual([p["name"] for p in ablation], ["PolicySelfWeight"])

    def test_spsa_fishtest_schedule_snr_stats_and_validation(self) -> None:
        """Verify Fishtest SPSA math, rollback triggers, k_claim parity, historic SNR backfill, batch/CLI validation, and dashboard."""
        stc_book = write_tiny_openings(self.tmp_path / "stc_fishtest_spsa.json", 40)
        self.assertIn("spsa_fishtest", mc.COORDINATOR_CAPABILITIES)

        # Validation: reject invalid schedules, non-positive c_mult/r_end, and lr/r_end mixing.
        base_spec = {
            "name": "spsa-val",
            "engine_ref": COMMIT_A,
            "no_nnue": True,
            "openings": str(stc_book),
            "pairs_per_batch": 2,
            "total_batches": 20,
            "params": [{"name": "PolicyLmrBias", "initial": 480, "min": 0, "max": 600, "step": 20}],
        }
        for bad_overrides in (
            {"schedule": "bogus"},
            {"schedule": "fishtest", "lr": 0.1},
            {"schedule": "legacy", "r_end": 0.005},
            {"schedule": "fishtest", "r_end": 0.0},
            {"schedule": "fishtest", "c_mult": 0.0},
            {"schedule": "fishtest", "c_mult": -1.0},
        ):
            with self.subTest(bad_overrides=bad_overrides), self.assertRaises(ValueError):
                self.store.create_spsa_job({**base_spec, **bad_overrides})

        # Unified schedule inference (P3-03): explicit --lr without --schedule infers legacy seamlessly.
        self.assertEqual(mc.normalize_spsa_schedule({"lr": 0.15}), ("legacy", 1.0, None, 0.15))
        self.assertEqual(mc.normalize_spsa_schedule({}), ("fishtest", 1.0, 0.005, None))
        cli_legacy_args = mc.build_parser().parse_args([
            "submit-spsa", "--server", self.url, "--engine-ref", COMMIT_A, "--lr", "0.15", "--params", "PolicyLmrBias",
        ])
        self.assertIsNone(cli_legacy_args.schedule)
        self.assertEqual(
            mc.normalize_spsa_schedule(
                {"schedule": cli_legacy_args.schedule, "c_mult": cli_legacy_args.c_mult, "r_end": cli_legacy_args.r_end, "lr": cli_legacy_args.lr}
            ),
            ("legacy", 1.0, None, 0.15),
        )

        # Batch submit pre-POST validation (P2-03): typo 'fishtset' or mixed fishtest+lr fails BEFORE posting job 0.
        for bad_job1 in (
            {"schedule": "fishtset"},
            {"schedule": "fishtest", "lr": 0.1},
        ):
            manifest = self.tmp_path / f"bad_batch_{bad_job1['schedule']}.json"
            manifest.write_text(
                json.dumps(
                    {
                        "jobs": [
                            {
                                "kind": "spsa",
                                "name": "batch-good-0",
                                "engine_ref": COMMIT_A,
                                "no_nnue": True,
                                "openings": str(stc_book),
                                "total_batches": 2,
                                "pairs_per_batch": 1,
                                "params": [{"name": "PolicyLmrBias", "initial": 480, "min": 0, "max": 600, "step": 20}],
                            },
                            {
                                "kind": "spsa",
                                "name": "batch-bad-1",
                                "engine_ref": COMMIT_A,
                                "no_nnue": True,
                                "openings": str(stc_book),
                                "total_batches": 2,
                                "pairs_per_batch": 1,
                                "params": [{"name": "PolicyLmrBias", "initial": 480, "min": 0, "max": 600, "step": 20}],
                                **bad_job1,
                            },
                        ]
                    }
                ),
                encoding="utf-8",
            )
            before_cnt = self.store.conn.execute("SELECT COUNT(*) FROM jobs").fetchone()[0]
            b_args = mc.build_parser().parse_args([
                "submit-batch", "--server", self.url, "--token", self.token, "--repo", str(REPO_ROOT), "--manifest", str(manifest),
            ])
            with self.assertRaises(ValueError):
                mc.cmd_submit_batch(b_args)
            after_cnt = self.store.conn.execute("SELECT COUNT(*) FROM jobs").fetchone()[0]
            self.assertEqual(before_cnt, after_cnt)

        # Default schedule is 'fishtest' with c_k = step * c_mult * (N / k)^gamma_exp and 0.45*(hi-lo) cap (P3-01).
        N = 1000
        job_resp = self.store.create_spsa_job(
            {
                "name": "fishtest-math-check",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "openings": str(stc_book),
                "pairs_per_batch": 2,
                "total_batches": N,
                "c_mult": 1.5,
                "r_end": 0.004,
                "A": 100.0,
                "gamma_exp": 0.101,
                "alpha_exp": 0.602,
                "params": [
                    {"name": "PolicyLmrBias", "initial": 400, "min": 0, "max": 600, "step": 20},
                    # NarrowKnob range=20 -> raw_c = 8*1.5*2.009 = 24.1 -> WITHOUT 0.45 cap gives 20/0, WITH 0.45 cap (=9.0) gives EXACT 19/1!
                    {"name": "NarrowKnob", "initial": 10, "min": 0, "max": 20, "step": 8},
                ],
            }
        )
        jid = job_resp["job_id"]
        row = self.store.conn.execute("SELECT config_json, summary_json FROM jobs WHERE job_id=?", (jid,)).fetchone()
        cfg = json.loads(row["config_json"])
        summary = json.loads(row["summary_json"])
        self.assertEqual(cfg["schedule"], "fishtest")
        self.assertEqual(cfg["c_mult"], 1.5)
        self.assertEqual(cfg["r_end"], 0.004)
        self.assertNotIn("lr", cfg)

        # At k=1, ck_scale == N^gamma_exp (~2.009) -> PolicyLmrBias c_i = 20 * 1.5 * 2.009 ≈ 60.3 (NOT 20!).
        p_start = self.store._build_spsa_task_payload(cfg, summary, task_idx=0, lease_epoch=1)
        expected_ck_1 = float(N) ** 0.101
        self.assertEqual(p_start["schedule"], "fishtest")
        self.assertEqual(p_start["c_mult"], 1.5)
        self.assertAlmostEqual(p_start["ck_scale"], round(expected_ck_1, 6), places=5)
        span_bias_start = abs(p_start["plus_opts"]["PolicyLmrBias"] - p_start["minus_opts"]["PolicyLmrBias"])
        self.assertAlmostEqual(span_bias_start, round(2.0 * 20.0 * 1.5 * expected_ck_1), delta=2)
        # Exact cap assertion (fails if 0.45 cap is removed): NarrowKnob must be {1, 19}, NOT {0, 20}!
        self.assertEqual(
            {p_start["plus_opts"]["NarrowKnob"], p_start["minus_opts"]["NarrowKnob"]},
            {1, 19},
        )

        # At k=N (updates_done = N - 1), ck_scale == 1.0 -> c_i == step * c_mult == 30.
        summary_end = {**summary, "updates_done": N - 1}
        p_end = self.store._build_spsa_task_payload(cfg, summary_end, task_idx=N - 1, lease_epoch=1)
        self.assertAlmostEqual(p_end["ck_scale"], 1.0, places=6)
        self.assertEqual(abs(p_end["plus_opts"]["PolicyLmrBias"] - p_end["minus_opts"]["PolicyLmrBias"]), 60)

        # Rollback guard (P1-01): legacy Coordinator omitting schedule/c_mult in payload_json or spsa_schedule_applied_update
        # in summary_json MUST be blocked by SQLite triggers for both fishtest AND legacy+c_mult!=1 jobs!
        with self.assertRaises(sqlite3.IntegrityError):
            self.store.conn.execute(
                "UPDATE tasks SET payload_json=? WHERE job_id=? AND task_idx=0",
                (json.dumps({"k_claim": 1, "ck_scale": 1.0, "delta": {"PolicyLmrBias": 1.0}}), jid),
            )
        stale_summary = {**summary, "updates_done": 1}
        stale_summary.pop("spsa_schedule_applied_update", None)
        with self.assertRaises(sqlite3.IntegrityError):
            self.store.conn.execute(
                "UPDATE jobs SET summary_json=? WHERE job_id=?",
                (json.dumps(stale_summary), jid),
            )
        self.store.cancel_job(jid)

        cm_leg_jid = self.store.create_spsa_job(
            {**base_spec, "name": "legacy-cmult-guard", "schedule": "legacy", "c_mult": 1.5, "lr": 0.1}
        )["job_id"]
        with self.assertRaises(sqlite3.IntegrityError):
            self.store.conn.execute(
                "UPDATE tasks SET payload_json=? WHERE job_id=? AND task_idx=0",
                (json.dumps({"k_claim": 1, "ck_scale": 1.0, "delta": {"PolicyLmrBias": 1.0}}), cm_leg_jid),
            )
        self.store.cancel_job(cm_leg_jid)

        # Async k_claim parity (P2-02): two tasks claimed in the same wave (k_claim=1) MUST produce identical |Δθ|
        # regardless of submission order!
        wave_jid = self.store.create_spsa_job(
            {
                "name": "fishtest-kclaim-wave",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "openings": str(stc_book),
                "pairs_per_batch": 2,
                "total_batches": 100,
                "r_end": 0.005,
                "A": 10.0,
                "params": [{"name": "PolicyLmrBias", "initial": 300, "min": 0, "max": 600, "step": 20}],
            }
        )["job_id"]
        wave_claim = self.store.claim_tasks(
            "w-wave", max_tasks=2, max_threads=2, worker_slots=2, has_nnue=False,
            worker_capabilities=mc.WORKER_CAPABILITIES, only_job_id=wave_jid,
        )
        t0, t1 = wave_claim["tasks"][0], wave_claim["tasks"][1]
        self.assertEqual(t0["spsa_payload"]["k_claim"], 1)
        self.assertEqual(t1["spsa_payload"]["k_claim"], 1)
        dummy_sha = "a" * 64
        deltas_applied: list[float] = []
        prev_th = 300.0
        for tk in (t1, t0):  # submit out-of-order!
            d_sign = float(tk["spsa_payload"]["delta"]["PolicyLmrBias"])
            w, l = (3, 1) if d_sign > 0 else (1, 3)
            self.store.submit_results(
                "w-wave", wave_jid,
                [{
                    "task_idx": tk["task_idx"], "lease_epoch": tk["lease_epoch"], "pair_idx": tk["pair_idx"],
                    "matchup_id": 0, "opening_id": tk["opening_id"], "rule": "freestyle", "spsa_pairs": 2,
                    "wins": w, "draws": 0, "losses": l, "forfeit": None,
                    "base_sha256": dummy_sha, "cand_sha256": dummy_sha,
                    "base_source": f"git:{COMMIT_A}", "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical", "cand_nnue_mode": "classical",
                }],
            )
            cur_th = float(mc.http_json(self.url, f"/api/jobs/{wave_jid}")["spsa"]["theta"]["PolicyLmrBias"])
            deltas_applied.append(round(cur_th - prev_th, 4))
            prev_th = cur_th
        self.assertAlmostEqual(deltas_applied[0], deltas_applied[1], places=3)
        self.store.cancel_job(wave_jid)

        # Verify exact Fishtest update step + param_stats SNR (strong signal vs pure zero-gradient noise, P3-02).
        snr_resp = self.store.create_spsa_job(
            {
                "name": "fishtest-snr-e2e",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "openings": str(stc_book),
                "pairs_per_batch": 2,
                "total_batches": 40,
                "r_end": 0.01,
                "A": 4.0,
                "tail_frac": 0.25,
                "params": [
                    {"name": "StrongSignal", "initial": 100, "min": 0, "max": 300, "step": 10},
                    {"name": "ZeroNoise", "initial": 100, "min": 0, "max": 300, "step": 10},
                ],
            }
        )
        sjid = snr_resp["job_id"]
        for step_idx in range(40):
            cl = self.store.claim_tasks(
                "w-fishtest", max_tasks=1, max_threads=1, has_nnue=False,
                worker_capabilities=mc.WORKER_CAPABILITIES, only_job_id=sjid,
            )
            t = cl["tasks"][0]
            delta_s = float(t["spsa_payload"]["delta"]["StrongSignal"])
            if step_idx % 4 == 0:
                wins, draws, losses = (4, 0, 0) if delta_s > 0 else (0, 0, 4)
            elif step_idx % 4 == 3:
                wins, draws, losses = (2, 1, 1) if delta_s > 0 else (1, 1, 2)
            else:
                wins, draws, losses = (3, 0, 1) if delta_s > 0 else (1, 0, 3)
            self.store.submit_results(
                "w-fishtest", sjid,
                [{
                    "task_idx": t["task_idx"], "lease_epoch": t["lease_epoch"], "pair_idx": t["pair_idx"],
                    "matchup_id": 0, "opening_id": t["opening_id"], "rule": "freestyle", "spsa_pairs": 2,
                    "wins": wins, "draws": draws, "losses": losses, "forfeit": None,
                    "base_sha256": dummy_sha, "cand_sha256": dummy_sha,
                    "base_source": f"git:{COMMIT_A}", "cand_source": f"git:{COMMIT_A}",
                    "base_nnue_mode": "classical", "cand_nnue_mode": "classical",
                }],
            )
        det = mc.http_json(self.url, f"/api/jobs/{sjid}")
        self.assertEqual(det["status"], "COMPLETED")
        pstats = det["spsa"]["param_stats"]
        self.assertGreater(det["spsa"]["avg_tail_int"]["StrongSignal"], 105)
        self.assertTrue(pstats["StrongSignal"]["significant"])
        self.assertGreater(pstats["StrongSignal"]["t_stat"], 3.0)
        self.assertGreater(pstats["StrongSignal"]["elo_signal"], 100.0)
        self.assertGreater(pstats["StrongSignal"]["drift_z"], 2.0)
        self.assertFalse(pstats["ZeroNoise"]["significant"])
        self.assertLess(abs(pstats["ZeroNoise"]["t_stat"]), 1.5)
        self.assertIn("p.strongSignal =", det["spsa"]["cpp_snippet"])
        self.assertIn("t=", det["spsa"]["cpp_snippet"])

        # Historic SQLite DB upgrade backfill (P2-01 & P3-02): simulate a legacy DB job that ran 9 updates
        # WITHOUT schedule/sig_sum/sig_sq_sum/noise_var_sum, then resumes for update 10 under new Coordinator.
        def run_legacy_10(strip_before_last: bool) -> dict[str, Any]:
            lj = self.store.create_spsa_job(
                {
                    "name": f"leg-hist-{strip_before_last}",
                    "engine_ref": COMMIT_A,
                    "no_nnue": True,
                    "openings": str(stc_book),
                    "pairs_per_batch": 2,
                    "total_batches": 10,
                    "lr": 0.15,
                    "seed": 77,
                    "params": [{"name": "PolicyLmrBias", "initial": 400, "min": 0, "max": 600, "step": 20}],
                }
            )["job_id"]
            outcomes = [(3, 0, 1), (1, 0, 3), (3, 1, 0), (2, 0, 2), (4, 0, 0), (1, 1, 2), (3, 0, 1), (0, 2, 2), (3, 0, 1), (1, 0, 3)]
            for idx_u, (w, d, l) in enumerate(outcomes):
                if strip_before_last and idx_u == 9:
                    # Strip new fields to emulate a pre-upgrade SQLite DB row resuming mid-run.
                    r_old = self.store.conn.execute("SELECT config_json, summary_json FROM jobs WHERE job_id=?", (lj,)).fetchone()
                    oc = json.loads(r_old["config_json"])
                    osumm = json.loads(r_old["summary_json"])
                    oc.pop("schedule", None)
                    oc.pop("c_mult", None)
                    for k_rm in ("sig_sum", "sig_sq_sum", "noise_var_sum", "param_stats", "spsa_schedule_applied_update"):
                        osumm.pop(k_rm, None)
                    self.store.conn.execute(
                        "UPDATE jobs SET config_json=?, summary_json=? WHERE job_id=?",
                        (json.dumps(oc), json.dumps(osumm), lj),
                    )
                cl = self.store.claim_tasks(
                    "w-leg", max_tasks=1, max_threads=1, has_nnue=False,
                    worker_capabilities=mc.WORKER_CAPABILITIES, only_job_id=lj,
                )
                tk = cl["tasks"][0]
                self.store.submit_results(
                    "w-leg", lj,
                    [{
                        "task_idx": tk["task_idx"], "lease_epoch": tk["lease_epoch"], "pair_idx": tk["pair_idx"],
                        "matchup_id": 0, "opening_id": tk["opening_id"], "rule": "freestyle", "spsa_pairs": 2,
                        "wins": w, "draws": d, "losses": l, "forfeit": None,
                        "base_sha256": dummy_sha, "cand_sha256": dummy_sha,
                        "base_source": f"git:{COMMIT_A}", "cand_source": f"git:{COMMIT_A}",
                        "base_nnue_mode": "classical", "cand_nnue_mode": "classical",
                    }],
                )
            return mc.http_json(self.url, f"/api/jobs/{lj}")["spsa"]["param_stats"]["PolicyLmrBias"]

        fresh_stats = run_legacy_10(strip_before_last=False)
        resumed_stats = run_legacy_10(strip_before_last=True)
        self.assertEqual(fresh_stats, resumed_stats)

        # Dashboard template displays schedule / r_end instead of `lr=undefined` (P3-04).
        dash_html = (REPO_ROOT / "scripts" / "cluster_dashboard_template.html").read_text(encoding="utf-8")
        self.assertIn("fishtest (r_end=", dash_html)
        self.assertNotIn("· lr=${cfg.lr} ·", dash_html)

    def test_worker_shutdown_suppresses_spurious_fault_on_running_job(self) -> None:
        """SIGTERM abort releases in-flight tasks cleanly, while real faults & game-1 forfeits STILL invalidate jobs (P1-02)."""
        stc_book = write_tiny_openings(self.tmp_path / "stc_sigterm.json", 10)
        dummy_bin = self.tmp_path / "dummy_sigterm_bin"
        dummy_bin.write_bytes(b"sigterm-bin")
        dummy_sha = mt.sha256_file(dummy_bin).lower()

        def make_worker(wid: str) -> mc.ClusterWorker:
            w_args = mc.build_parser().parse_args([
                "worker", "--server", self.url, "--token", self.token,
                "--name", wid, "--worker-id", wid,
                "--work-dir", str(self.tmp_path / f"work_{wid}"),
                "--nnue", "<internal>",
                "--max-threads", "1", "--slots", "1", "--poll", "0.02",
                "--idle-exit-seconds", "0.1",
            ])
            w = mc.ClusterWorker(w_args)
            w.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
            return w

        # 1. Clean SIGTERM child-engine abort (-15) on running SPSA releases task back to pending (NOT INVALID).
        spsa_jid = self.store.create_spsa_job(
            {
                "name": "sigterm-spsa-clean",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(stc_book),
                "pairs_per_batch": 1,
                "total_batches": 4,
                "params": [{"name": "PolicyLmrBias", "initial": 480, "min": 300, "max": 600, "step": 20}],
            }
        )["job_id"]
        w_clean = make_worker("w-sigterm-clean")
        calls = {"n": 0}

        def simulate_sigterm_interrupt(**kwargs: Any) -> dict[str, Any]:
            calls["n"] += 1
            w_clean._stop_event.set()
            raise RuntimeError("engine terminated with code -15: []")

        orig_play = mt.play_opening_pair
        mt.play_opening_pair = simulate_sigterm_interrupt  # type: ignore[assignment]
        try:
            w_clean.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        self.assertGreaterEqual(calls["n"], 1)
        det = mc.http_json(self.url, f"/api/jobs/{spsa_jid}")
        self.assertNotEqual(det["status"], "INVALID")
        self.assertIsNone(det["fault_reason"])
        pending_cnt = self.store.conn.execute(
            "SELECT COUNT(*) FROM tasks WHERE job_id=? AND state='pending'", (spsa_jid,)
        ).fetchone()[0]
        self.assertEqual(pending_cnt, 4)
        self.store.cancel_job(spsa_jid)

        # 2. Real fault (illegal move / SIGSEGV) occurring concurrently with worker shutdown MUST still invalidate SPSA!
        spsa_bad_jid = self.store.create_spsa_job(
            {
                "name": "sigterm-spsa-real-fault",
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "movetime",
                "movetime": 50,
                "openings": str(stc_book),
                "pairs_per_batch": 1,
                "total_batches": 4,
                "params": [{"name": "PolicyLmrBias", "initial": 480, "min": 300, "max": 600, "step": 20}],
            }
        )["job_id"]
        w_fault = make_worker("w-sigterm-fault")

        def simulate_real_fault_during_shutdown(**kwargs: Any) -> dict[str, Any]:
            w_fault._stop_event.set()
            raise RuntimeError("engine terminated with code -11: ['segfault']")

        mt.play_opening_pair = simulate_real_fault_during_shutdown  # type: ignore[assignment]
        try:
            w_fault.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        det_bad = mc.http_json(self.url, f"/api/jobs/{spsa_bad_jid}")
        self.assertEqual(det_bad["status"], "INVALID")
        self.assertIn("code -11", det_bad["fault_reason"] or "")

        # 3. SPRT game 1 time forfeit + game 2 SIGTERM (-15): play_opening_pair MUST preserve game 1 forfeit -> INVALID!
        sprt_jid = self.store.create_sprt_job(
            {
                "name": "sigterm-sprt-g1-forfeit",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "no_nnue": True,
                "mode": "nodes",
                "nodes": 500,
                "max_pairs": 4,
                "openings": str(stc_book),
            }
        )["job_id"]
        w_sprt = make_worker("w-sigterm-sprt")
        g_idx = {"i": 0}
        orig_single = mt.play_single_game

        def fake_single_game(*args: Any, **kwargs: Any) -> dict[str, Any]:
            g_idx["i"] += 1
            if g_idx["i"] == 1:
                return {"winner": "white", "end": "time_forfeit", "forfeit": {"reason": "time_forfeit", "side": "black"}, "plies": 3, "moves": ["7,7", "7,8", "8,8"], "search": []}
            w_sprt._stop_event.set()
            raise RuntimeError("engine terminated with code -15: []")

        mt.play_single_game = fake_single_game  # type: ignore[assignment]
        try:
            w_sprt.run()
        finally:
            mt.play_single_game = orig_single  # type: ignore[assignment]

        det_sprt = mc.http_json(self.url, f"/api/jobs/{sprt_jid}")
        self.assertEqual(det_sprt["status"], "INVALID")
        self.assertIn("game 1 already forfeited", det_sprt["fault_reason"] or "")

        # 4. _is_shutdown_engine_abort discrimination: covers wait()/send() + Windows CTRL-C, rejects crashes/None/exit(1).
        for clean_msg in (
            "engine terminated with code -15: []",
            "engine terminated with code -2: []",
            "engine terminated with code 143: []",
            "engine terminated with code 130: []",
            "engine terminated with code -1073741510: []",
            "engine terminated with code 3221225786: []",
            "engine exited unexpectedly (-15): []",
            "engine exited unexpectedly (-2): []",
            "engine exited unexpectedly (143): []",
            "engine exited unexpectedly (3221225786): []",
        ):
            self.assertTrue(mc._is_shutdown_engine_abort(RuntimeError(clean_msg)), clean_msg)
        for non_clean_msg in (
            "engine terminated with code None: []",
            "engine terminated with code 1: []",
            "engine terminated with code -11: ['segfault']",
            "engine terminated with code -9: []",
            "engine terminated with code -6: []",
            "engine terminated with code 3221225477: []",
            "engine exited unexpectedly (-11): []",
            "engine exited unexpectedly (None): []",
            "engine exited unexpectedly (1): []",
            "pair game 1 already forfeited ({'side': 'black'}) before game 2 aborted (RuntimeError)",
        ):
            self.assertFalse(mc._is_shutdown_engine_abort(RuntimeError(non_clean_msg)), non_clean_msg)

        # 5. Cgroup simultaneous SIGTERM race: child dies with -15 BEFORE _stop_event is set, then _stop_event
        #    fires within the grace window -> task released cleanly (NOT INVALID).
        race_jid = self.store.create_sprt_job(
            {
                "name": "sigterm-cgroup-race",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "no_nnue": True,
                "mode": "nodes",
                "nodes": 500,
                "max_pairs": 4,
                "openings": str(stc_book),
            }
        )["job_id"]
        w_race = make_worker("w-sigterm-race")
        w_race._shutdown_abort_grace_s = 0.5
        race_calls = {"n": 0}

        def simulate_cgroup_race(**kwargs: Any) -> dict[str, Any]:
            race_calls["n"] += 1
            # Schedule _stop_event 50ms AFTER the child engine raises SIGTERM (simulating KillMode=control-group).
            threading.Timer(0.05, w_race._stop_event.set).start()
            raise RuntimeError("engine exited unexpectedly (-15): []")

        mt.play_opening_pair = simulate_cgroup_race  # type: ignore[assignment]
        try:
            w_race.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        self.assertGreaterEqual(race_calls["n"], 1)
        det_race = mc.http_json(self.url, f"/api/jobs/{race_jid}")
        self.assertNotEqual(det_race["status"], "INVALID")
        self.assertIsNone(det_race["fault_reason"])
        race_pending_cnt = self.store.conn.execute(
            "SELECT COUNT(*) FROM tasks WHERE job_id=? AND state='pending'", (race_jid,)
        ).fetchone()[0]
        self.assertEqual(race_pending_cnt, 4)
        self.store.cancel_job(race_jid)

        # 6. Unprompted external SIGTERM while worker is NOT stopping STILL faults & invalidates after grace expires!
        unprompted_jid = self.store.create_sprt_job(
            {
                "name": "sigterm-unprompted-kill",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "no_nnue": True,
                "mode": "nodes",
                "nodes": 500,
                "max_pairs": 4,
                "openings": str(stc_book),
            }
        )["job_id"]
        w_unprompted = make_worker("w-sigterm-unprompted")
        w_unprompted._shutdown_abort_grace_s = 0.05

        def simulate_unprompted_sigterm(**kwargs: Any) -> dict[str, Any]:
            raise RuntimeError("engine terminated with code -15: []")

        mt.play_opening_pair = simulate_unprompted_sigterm  # type: ignore[assignment]
        try:
            w_unprompted.run()
        finally:
            mt.play_opening_pair = orig_play  # type: ignore[assignment]

        det_unprompted = mc.http_json(self.url, f"/api/jobs/{unprompted_jid}")
        self.assertEqual(det_unprompted["status"], "INVALID")
        self.assertIn("code -15", det_unprompted["fault_reason"] or "")

    def test_pause_resume_and_auto_waiting_cpu_lifecycle(self) -> None:
        """Auto-pause (waiting_cpu) with 0/incompatible CPUs, manual pause/resume, active_seconds freeze, and in-flight finish."""
        book = write_tiny_openings(self.tmp_path / "elastic_pause.json", 16)
        created = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "elastic-pause-sprt",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "threads": 2,
                "openings": str(book),
                "min_pairs": 10,
                "max_pairs": 12,
                "batch_size": 2,
                "no_nnue": True,
            },
            token=self.token,
        )
        jid = created["job_id"]

        # 1. With 0 online workers -> waiting_cpu (no_online_workers) & fleet.waiting_for_cpu=True
        ov0 = mc.http_json(self.url, "/api/overview")
        self.assertEqual(ov0["fleet"]["state"], "QUEUED")
        self.assertTrue(ov0["fleet"]["waiting_for_cpu"])
        self.assertEqual(ov0["fleet"]["waiting_cpu_jobs"], 1)
        j0 = next(j for j in ov0["jobs"] if j["job_id"] == jid)
        self.assertEqual(j0["compute_state"], "waiting_cpu")
        self.assertEqual(j0["wait_reason"], "no_online_workers")
        self.assertEqual(j0["active_seconds"], 0.0)

        # 2. Online 1T worker cannot run 2T job -> waiting_cpu (no_compatible_workers)
        mc.http_json(
            self.url,
            "/api/workers/heartbeat",
            "POST",
            {
                "worker_id": "w-small",
                "name": "small-1t",
                "contributor": "owner",
                "platform": "Linux",
                "arch": "x86_64",
                "cpu_count": 2,
                "max_threads": 1,
                "slots": 1,
                "busy_slots": 0,
                "capabilities": list(mc.WORKER_CAPABILITIES),
                "has_nnue": False,
            },
            token=self.token,
        )
        ov1 = mc.http_json(self.url, "/api/overview")
        j1 = next(j for j in ov1["jobs"] if j["job_id"] == jid)
        self.assertEqual(j1["compute_state"], "waiting_cpu")
        self.assertEqual(j1["wait_reason"], "no_compatible_workers")
        self.assertEqual(j1["compatible_online_workers"], 0)

        # 3. Compatible 4T worker joins & claims 2 pairs -> active!
        mc.http_json(
            self.url,
            "/api/workers/heartbeat",
            "POST",
            {
                "worker_id": "w-big",
                "name": "big-4t",
                "contributor": "owner",
                "platform": "Linux",
                "arch": "x86_64",
                "cpu_count": 8,
                "max_threads": 4,
                "slots": 2,
                "busy_slots": 1,
                "capabilities": list(mc.WORKER_CAPABILITIES),
                "has_nnue": False,
            },
            token=self.token,
        )
        cl = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {
                "worker_id": "w-big",
                "max_tasks": 2,
                "max_threads": 4,
                "slots": 2,
                "has_nnue": False,
                "capabilities": list(mc.WORKER_CAPABILITIES),
            },
            token=self.token,
        )
        self.assertEqual(cl["job"]["job_id"], jid)
        self.assertEqual(len(cl["tasks"]), 2)
        det_run = mc.http_json(self.url, f"/api/jobs/{jid}")
        self.assertEqual(det_run["status"], "running")
        self.assertEqual(det_run["compute_state"], "active")
        self.assertEqual(det_run["compatible_online_workers"], 1)

        # 4. Pause job via CLI/API -> heartbeat notifies pause_jobs (NOT cancel_jobs!), new claims blocked,
        #    in-flight pair still accepted without clobbering status back to 'running'!
        pause_resp = mc.http_json(self.url, f"/api/jobs/{jid}/pause", "POST", {}, token=self.token)
        self.assertEqual(pause_resp["status"], "paused")

        hb_p = mc.http_json(
            self.url,
            "/api/workers/heartbeat",
            "POST",
            {
                "worker_id": "w-big",
                "name": "big-4t",
                "contributor": "owner",
                "platform": "Linux",
                "arch": "x86_64",
                "cpu_count": 8,
                "max_threads": 4,
                "slots": 2,
                "busy_slots": 1,
                "current_job_id": jid,
                "active_tasks": [[jid, cl["tasks"][0]["task_idx"], cl["tasks"][0]["lease_epoch"]]],
            },
            token=self.token,
        )
        self.assertIn(jid, hb_p["pause_jobs"])
        self.assertNotIn(jid, hb_p["cancel_jobs"])

        # Cannot claim paused job
        cl_none = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": "w-big", "max_tasks": 2, "max_threads": 4, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
            token=self.token,
        )
        self.assertIsNone(cl_none["job"])

        # Cannot delete paused job before cancelling
        with self.assertRaises(mc.HTTPClientError) as del_ctx:
            mc.http_json(self.url, f"/api/jobs/{jid}", "DELETE", None, token=self.token)
        self.assertEqual(del_ctx.exception.status_code, 409)

        # Release unstarted pair 1 -> goes back to pending; finish in-flight pair 0 -> accepted, job stays paused!
        mc.http_json(
            self.url,
            "/api/tasks/release",
            "POST",
            {"worker_id": "w-big", "job_id": jid, "task_indices": [[cl["tasks"][1]["task_idx"], cl["tasks"][1]["lease_epoch"]]]},
            token=self.token,
        )
        sub_p = mc.http_json(
            self.url,
            "/api/tasks/submit",
            "POST",
            {
                "worker_id": "w-big",
                "job_id": jid,
                "results": [make_git_result(cl["tasks"][0]["task_idx"], cl["tasks"][0]["lease_epoch"])],
            },
            token=self.token,
        )
        self.assertEqual(sub_p["accepted"], 1)
        self.assertEqual(sub_p["job_status"], "paused")
        det_p = mc.http_json(self.url, f"/api/jobs/{jid}")
        self.assertEqual(det_p["status"], "paused")
        self.assertEqual(det_p["compute_state"], "paused")
        self.assertEqual(det_p["done_tasks"], 1)
        self.assertIsNotNone(det_p["paused_at"])

        # 5. Resume -> restores 'running', worker immediately claims task 1!
        res_resp = mc.http_json(self.url, f"/api/jobs/{jid}/resume", "POST", {}, token=self.token)
        self.assertEqual(res_resp["status"], "running")
        cl2 = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": "w-big", "max_tasks": 1, "max_threads": 4, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
            token=self.token,
        )
        self.assertEqual(cl2["job"]["job_id"], jid)
        self.assertEqual(cl2["tasks"][0]["task_idx"], 1)

        # Pause again and cancel directly from paused state
        mc.http_json(self.url, f"/api/jobs/{jid}/pause", "POST", {}, token=self.token)
        can = mc.http_json(self.url, f"/api/jobs/{jid}/cancel", "POST", {}, token=self.token)
        self.assertEqual(can["status"], "CANCELLED")

    def test_elastic_draining_tolerates_disconnect_and_clean_release_but_rejects_trusted_fault(self) -> None:
        """Elastic draining finalizes cleanly on volunteer release/disconnect while trusted engine faults STILL invalidate."""
        book = write_tiny_openings(self.tmp_path / "elastic_drain.json", 64)

        # A. Graceful release during elastic draining -> H1_ACCEPTED (NOT INVALID!)
        jid_rel = self.store.create_sprt_job(
            {
                "name": "elastic-release-drain",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "elastic",
                "no_nnue": True,
            }
        )["job_id"]
        c1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        c2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.store.submit_results("w1", jid_rel, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c1["tasks"]])
        r_drain = self.store.submit_results(
            "w2", jid_rel, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c2["tasks"][:-1]]
        )
        self.assertEqual(r_drain["job_status"], "draining")

        released = self.store.release_tasks("w2", jid_rel, [[c2["tasks"][-1]["task_idx"], c2["tasks"][-1]["lease_epoch"]]])
        self.assertEqual(released, 1)
        det_rel = self.store.get_job_detail(jid_rel)
        self.assertEqual(det_rel["status"], "H1_ACCEPTED")
        self.assertEqual(det_rel["elastic_reclaimed_leases"], 1)

        # B. Dead/disconnected worker lease expiry during elastic draining -> H1_ACCEPTED (NOT INVALID!)
        jid_exp = self.store.create_sprt_job(
            {
                "name": "elastic-expire-drain",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "elastic",
                "no_nnue": True,
            }
        )["job_id"]
        e1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        e2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.store.submit_results("w1", jid_exp, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in e1["tasks"]])
        r_d2 = self.store.submit_results(
            "w2", jid_exp, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in e2["tasks"][:-1]]
        )
        self.assertEqual(r_d2["job_status"], "draining")
        with self.store._tx():
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at = ? WHERE job_id = ? AND state = 'leased'",
                (time.time() - 5.0, jid_exp),
            )
        det_exp = self.store.get_job_detail(jid_exp)
        self.assertEqual(det_exp["status"], "H1_ACCEPTED")
        self.assertEqual(det_exp["elastic_reclaimed_leases"], 1)

        # C. Real engine fault from trusted worker during elastic draining STILL invalidates!
        jid_flt = self.store.create_sprt_job(
            {
                "name": "elastic-trusted-fault",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "elastic",
                "no_nnue": True,
            }
        )["job_id"]
        f1 = self.store.claim_tasks("w1", max_tasks=30, max_threads=2)
        f2 = self.store.claim_tasks("w2", max_tasks=24, max_threads=2)
        self.store.submit_results("w1", jid_flt, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in f1["tasks"]])
        self.store.submit_results("w2", jid_flt, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in f2["tasks"][:-1]])
        last_t = f2["tasks"][-1]
        r_flt = self.store.submit_results(
            "w2", jid_flt, [{"task_idx": last_t["task_idx"], "lease_epoch": last_t["lease_epoch"], "fault": "engine crash"}]
        )
        self.assertEqual(r_flt["job_status"], "INVALID")

    def test_auth_roles_contributor_keys_community_isolation_and_weight_sync(self) -> None:
        """Admin/worker role separation, revocable contributor keys, community fault quarantine, weight sync, and dashboard UI."""
        book = write_tiny_openings(self.tmp_path / "roles_book.json", 12)
        weights_dir = self.tmp_path / "hosted_weights"
        weights_dir.mkdir()
        w_file = weights_dir / "mix9svq_test.bin.lz4"
        w_file.write_bytes(b"fake-mix9svq-weight-payload-v1")
        w_sha = mt.sha256_file(w_file).lower()

        role_store = mc.ClusterStore(
            self.tmp_path / "roles.db",
            repo_dir=REPO_ROOT,
            draining_policy="elastic",
            weights_dirs=[weights_dir],
        )
        # Reject invalid server token combos
        with self.assertRaises(ValueError):
            mc.ClusterHTTPServer(("127.0.0.1", 0), role_store, token="", worker_token="w-only")
        with self.assertRaises(ValueError):
            mc.ClusterHTTPServer(("127.0.0.1", 0), role_store, token="same-tok", worker_token="same-tok")

        admin_tok = "admin-secret-999"
        worker_tok = "worker-shared-888"
        role_srv = mc.ClusterHTTPServer(
            ("127.0.0.1", 0), role_store, token=admin_tok, worker_token=worker_tok
        )
        role_port = role_srv.server_address[1]
        role_url = f"http://127.0.0.1:{role_port}"
        t = threading.Thread(target=role_srv.serve_forever, daemon=True)
        t.start()
        try:
            health = mc.http_json(role_url, "/api/health")
            self.assertEqual(health["draining_policy"], "elastic")
            self.assertTrue(health["auth_roles_enabled"])
            self.assertEqual(health["weight_artifacts_count"], 1)
            for cap in ("pause_resume", "elastic_draining", "worker_auth_roles", "contributor_keys", "weight_artifacts"):
                self.assertIn(cap, health["capabilities"])

            # Shared worker token CANNOT invoke admin endpoints (403 Forbidden)
            with self.assertRaises(mc.HTTPClientError) as e_job:
                mc.http_json(role_url, "/api/jobs", "POST", {"kind": "sprt"}, token=worker_tok)
            self.assertEqual(e_job.exception.status_code, 403)
            with self.assertRaises(mc.HTTPClientError) as e_keys:
                mc.http_json(role_url, "/api/keys", "GET", None, token=worker_tok)
            self.assertEqual(e_keys.exception.status_code, 403)

            # Shared worker token CAN access weight manifest and heartbeat
            wm = mc.http_json(role_url, "/api/artifacts/weights", "GET", None, token=worker_tok)
            self.assertEqual(len(wm["weights"]), 1)
            self.assertEqual(wm["weights"][0]["sha256"], w_sha)

            # Admin creates a revocable community contributor key for 'alice'
            k_alice = mc.http_json(
                role_url,
                "/api/keys",
                "POST",
                {"contributor": "alice", "trust_level": "community"},
                token=admin_tok,
            )
            alice_tok = k_alice["token"]
            alice_kid = k_alice["key_id"]
            self.assertTrue(alice_tok.startswith("mk_"))
            k_list = mc.http_json(role_url, "/api/keys", "GET", None, token=admin_tok)["keys"]
            self.assertEqual(len(k_list), 1)
            self.assertNotIn("token", k_list[0])
            self.assertNotIn("key_hash", k_list[0])

            # Alice's key binds contributor='alice' and trust_level='community' even if payload tries to spoof!
            mc.http_json(
                role_url,
                "/api/workers/heartbeat",
                "POST",
                {
                    "worker_id": "w-alice-1",
                    "name": "alice-laptop",
                    "contributor": "spoofed-name",
                    "platform": "Windows",
                    "arch": "AMD64",
                    "cpu_count": 8,
                    "max_threads": 4,
                    "slots": 4,
                },
                token=alice_tok,
            )
            # Alice's key cannot call admin routes (403)
            with self.assertRaises(mc.HTTPClientError) as e_alice_adm:
                mc.http_json(role_url, "/api/workers/prune", "POST", {}, token=alice_tok)
            self.assertEqual(e_alice_adm.exception.status_code, 403)

            # Admin creates a classical job; Alice claims and submits 5 faults -> job NEVER becomes INVALID,
            # task returns to pending each time, and after 5 faults Alice's worker is quarantined!
            jid = mc.http_json(
                role_url,
                "/api/jobs",
                "POST",
                {
                    "kind": "sprt",
                    "name": "community-isolation",
                    "preset": "stc",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(book),
                    "max_pairs": 6,
                    "no_nnue": True,
                },
                token=admin_tok,
            )["job_id"]
            for i in range(mc.COMMUNITY_FAULT_QUARANTINE_THRESHOLD):
                cl = mc.http_json(
                    role_url,
                    "/api/tasks/claim",
                    "POST",
                    {"worker_id": "w-alice-1", "max_tasks": 1, "max_threads": 4, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
                    token=alice_tok,
                )
                self.assertEqual(cl["job"]["job_id"], jid)
                t0 = cl["tasks"][0]
                sub = mc.http_json(
                    role_url,
                    "/api/tasks/submit",
                    "POST",
                    {
                        "worker_id": "w-alice-1",
                        "job_id": jid,
                        "results": [{"task_idx": t0["task_idx"], "lease_epoch": t0["lease_epoch"], "fault": f"sleep glitch {i}"}],
                    },
                    token=alice_tok,
                )
                self.assertEqual(sub["accepted"], 1)
                self.assertEqual(sub["job_status"], "running")

            # Next claim by Alice is quarantined!
            cl_q = mc.http_json(
                role_url,
                "/api/tasks/claim",
                "POST",
                {"worker_id": "w-alice-1", "max_tasks": 1, "max_threads": 4, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
                token=alice_tok,
            )
            self.assertIsNone(cl_q["job"])
            self.assertTrue(cl_q.get("quarantined"))

            det_iso = mc.http_json(role_url, f"/api/jobs/{jid}")
            self.assertEqual(det_iso["status"], "running")
            self.assertEqual(det_iso["community_faults"], mc.COMMUNITY_FAULT_QUARANTINE_THRESHOLD)

            # Revoke Alice's key -> immediate 401; unknown key -> 404
            rev = mc.http_json(role_url, f"/api/keys/{alice_kid}/revoke", "POST", {}, token=admin_tok)
            self.assertFalse(rev["enabled"])
            with self.assertRaises(mc.HTTPClientError) as e_rev:
                mc.http_json(role_url, "/api/workers/heartbeat", "POST", {"worker_id": "w-alice-1"}, token=alice_tok)
            self.assertEqual(e_rev.exception.status_code, 401)
            with self.assertRaises(mc.HTTPClientError) as e_404:
                mc.http_json(role_url, "/api/keys/key-does-not-exist/revoke", "POST", {}, token=admin_tok)
            self.assertEqual(e_404.exception.status_code, 404)

            # Worker --sync-weights downloads and SHA-256 verifies hosted NNUE weight cleanly
            w_args = mc.build_parser().parse_args([
                "worker", "--server", role_url, "--token", worker_tok,
                "--name", "sync-node", "--contributor", "bob",
                "--work-dir", str(self.tmp_path / "work_sync"),
                "--nnue", "<internal>",
                "--sync-weights",
                "--max-threads", "2", "--slots", "2",
            ])
            w_sync = mc.ClusterWorker(w_args)
            self.assertEqual(w_sync.nnue_by_sha, {})
            synced = w_sync._sync_weights_from_coordinator()
            self.assertEqual(synced, 1)
            self.assertIn(w_sha, w_sync.nnue_by_sha)
            self.assertTrue(w_sync.nnue_by_sha[w_sha].is_file())
            self.assertEqual(mt.sha256_file(w_sync.nnue_by_sha[w_sha]).lower(), w_sha)
            w_sync._send_heartbeat()

            ov = mc.http_json(role_url, "/api/overview")
            c_names = {c["contributor"] for c in ov["contributors"]}
            self.assertIn("alice", c_names)
            self.assertIn("bob", c_names)
            self.assertNotIn("spoofed-name", c_names)

            # Dashboard HTML includes elastic pause/resume, contributor leaderboard, and quick-join markers
            with urlrequest.urlopen(role_url + "/", timeout=5) as resp:
                html = resp.read().decode("utf-8")
            for marker in ("contributors-table", "btn-join-help", "data-pause", "data-resume", "waiting_for_cpu"):
                self.assertIn(marker, html)
        finally:
            role_srv.shutdown()
            role_srv.server_close()
            role_store.close()

    def test_astra_r1_worker_pause_resume_strict_draining_trust_idempotency_and_hardening(self) -> None:
        """Regression tests for Astra R1 P1-01..P1-05 and P2-01..P2-07 through real ClusterWorker control flow."""
        book = write_tiny_openings(self.tmp_path / "r1_reg.json", 64)
        dummy_bin = self.tmp_path / "dummy_r1_bin"
        dummy_bin.write_bytes(b"dummy-r1-bin")
        dummy_sha = mt.sha256_file(dummy_bin).lower()

        def make_worker(wid: str, srv_url: str, tok: str, **extra: Any) -> mc.ClusterWorker:
            cli = [
                "worker", "--server", srv_url, "--token", tok,
                "--name", wid, "--worker-id", wid,
                "--work-dir", str(self.tmp_path / f"work_{wid}"),
                "--nnue", "<internal>",
                "--max-threads", str(extra.get("max_threads", 1)),
                "--slots", str(extra.get("slots", 1)),
                "--poll", "0.02",
                "--idle-exit-seconds", "0.1",
            ]
            if extra.get("sync_weights"):
                cli.append("--sync-weights")
            w_args = mc.build_parser().parse_args(cli)
            w = mc.ClusterWorker(w_args)
            w.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
            return w

        # --- P1-01 & P2-01: Real ClusterWorker pause -> submit -> resume continues on SAME worker,
        #     and paused job with in-flight lease does NOT emit ALL_IDLE ---
        jid1 = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "r1-pause-resume-worker",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 10,
                "max_pairs": 3,
                "batch_size": 3,
                "no_nnue": True,
            },
            token=self.token,
        )["job_id"]
        w1 = make_worker("w-r1-pause", self.url, self.token, max_threads=1, slots=1)
        orig_play_pair = mt.play_opening_pair
        play_calls = {"n": 0}
        fleet_while_paused_inflight: dict[str, Any] = {}

        def fake_play_pair_pause(**kwargs: Any) -> dict[str, Any]:
            play_calls["n"] += 1
            if play_calls["n"] == 1:
                # Pause job while pair 0 is in flight; verify fleet stays BUSY (P2-01)!
                mc.http_json(self.url, f"/api/jobs/{jid1}/pause", "POST", {}, token=self.token)
                fleet_while_paused_inflight.update(mc.http_json(self.url, "/api/overview")["fleet"])
                # Deliver heartbeat so worker observes pause_jobs BEFORE finishing pair 0
                w1._send_heartbeat()
            win_moves_b = ["7,7", "6,6", "7,8", "6,7", "7,9", "6,8", "7,10", "6,9", "7,11"]
            return {
                "game_cand_black": {"winner": "black", "end": "win", "forfeit": None, "plies": 9, "moves": win_moves_b, "search": []},
                "game_cand_white": {"winner": "black", "end": "win", "forfeit": None, "plies": 9, "moves": win_moves_b, "search": []},
                "cand_wins": 1, "draws": 0, "cand_losses": 1, "pair_bin": 2,
            }

        mt.play_opening_pair = fake_play_pair_pause  # type: ignore[assignment]
        try:
            cl1 = mc.http_json(
                self.url, "/api/tasks/claim", "POST",
                {"worker_id": w1.worker_id, "max_tasks": 3, "max_threads": 1, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
                token=self.token,
            )
            self.assertEqual(len(cl1["tasks"]), 3)
            w1._execute_batch(cl1["job"], cl1["tasks"])
            # P2-01: fleet was BUSY while paused job had in-flight lease
            self.assertEqual(fleet_while_paused_inflight.get("state"), "BUSY")
            # P1-01: worker MUST NOT mark paused job as cancelled!
            self.assertNotIn(jid1, w1._cancel_jobs)
            self.assertEqual(play_calls["n"], 1)
            det_p = mc.http_json(self.url, f"/api/jobs/{jid1}")
            self.assertEqual(det_p["status"], "paused")
            self.assertEqual(det_p["done_tasks"], 1)

            # Resume -> SAME worker re-claims and finishes remaining 2 pairs cleanly!
            mc.http_json(self.url, f"/api/jobs/{jid1}/resume", "POST", {}, token=self.token)
            cl2 = mc.http_json(
                self.url, "/api/tasks/claim", "POST",
                {"worker_id": w1.worker_id, "max_tasks": 3, "max_threads": 1, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
                token=self.token,
            )
            self.assertEqual(len(cl2["tasks"]), 2)
            w1._execute_batch(cl2["job"], cl2["tasks"])
            self.assertEqual(play_calls["n"], 3)
            self.assertEqual(mc.http_json(self.url, f"/api/jobs/{jid1}")["done_tasks"], 3)
        finally:
            mt.play_opening_pair = orig_play_pair  # type: ignore[assignment]

        # --- P1-02: Strict SPRT paused right before in-flight completion crosses bound with prefetched unstarted task ---
        jid2 = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "r1-pause-strict-bound",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "strict",
                "no_nnue": True,
            },
            token=self.token,
        )["job_id"]
        # Seed 52 double-wins so pair 52 (53rd pair) crosses H1_ACCEPTED bound!
        pre_c = self.store.claim_tasks("w-seed", max_tasks=52, max_threads=2)
        self.store.submit_results("w-seed", jid2, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in pre_c["tasks"]])
        w2 = make_worker("w-r1-bound", self.url, self.token, max_threads=1, slots=1)

        def fake_play_pair_cross_bound(**kwargs: Any) -> dict[str, Any]:
            # Pause while pair 52 is running and pair 53 is still prefetched in task_queue!
            mc.http_json(self.url, f"/api/jobs/{jid2}/pause", "POST", {}, token=self.token)
            w2._send_heartbeat()
            win_moves_b = ["7,7", "6,6", "7,8", "6,7", "7,9", "6,8", "7,10", "6,9", "7,11"]
            win_moves_w = ["7,7", "6,6", "8,8", "6,7", "8,9", "6,8", "8,10", "6,9", "9,9", "6,10"]
            return {
                "game_cand_black": {"winner": "black", "end": "win", "forfeit": None, "plies": 9, "moves": win_moves_b, "search": []},
                "game_cand_white": {"winner": "white", "end": "win", "forfeit": None, "plies": 10, "moves": win_moves_w, "search": []},
                "cand_wins": 2, "draws": 0, "cand_losses": 0, "pair_bin": 4,
            }

        mt.play_opening_pair = fake_play_pair_cross_bound  # type: ignore[assignment]
        try:
            cl_b = mc.http_json(
                self.url, "/api/tasks/claim", "POST",
                {"worker_id": w2.worker_id, "max_tasks": 2, "max_threads": 1, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
                token=self.token,
            )
            self.assertEqual(len(cl_b["tasks"]), 2)
            w2._execute_batch(cl_b["job"], cl_b["tasks"])
            det_b = mc.http_json(self.url, f"/api/jobs/{jid2}")
            # MUST finalize H1_ACCEPTED cleanly, NEVER INVALID!
            self.assertEqual(det_b["status"], "H1_ACCEPTED")
        finally:
            mt.play_opening_pair = orig_play_pair  # type: ignore[assignment]

        # --- P1-05: 2nd Ctrl+C (KeyboardInterrupt) harvests completed fault and NEVER releases started tasks ---
        jid5 = self.store.create_sprt_job(
            {
                "name": "r1-second-ctrl-c",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 4,
                "batch_size": 2,
                "no_nnue": True,
            }
        )["job_id"]
        w5 = make_worker("w-r1-ctrlc", self.url, self.token, max_threads=1, slots=1)
        orig_wait = mc.concurrent.futures.wait

        def fake_play_fault(**kwargs: Any) -> dict[str, Any]:
            raise RuntimeError("engine exited rc=-11")

        def fake_wait_interrupt(fs: Any, **kwargs: Any) -> Any:
            # Wait until task 0's future is already done, then raise KeyboardInterrupt like 2nd Ctrl+C!
            done, pending = orig_wait(fs, timeout=5.0, return_when=mc.concurrent.futures.FIRST_COMPLETED)
            self.assertTrue(done)
            raise KeyboardInterrupt

        mt.play_opening_pair = fake_play_fault  # type: ignore[assignment]
        mc.concurrent.futures.wait = fake_wait_interrupt  # type: ignore[assignment]
        try:
            cl5 = self.store.claim_tasks(w5.worker_id, max_tasks=2, max_threads=1)
            with self.assertRaises(KeyboardInterrupt):
                w5._execute_batch(cl5["job"], cl5["tasks"])
        finally:
            mt.play_opening_pair = orig_play_pair  # type: ignore[assignment]
            mc.concurrent.futures.wait = orig_wait  # type: ignore[assignment]

        # Task 0 (started, faulted) MUST be spooled & NOT released back to pending; task 1 (unstarted) WAS released!
        t0_row = self.store.conn.execute("SELECT state FROM tasks WHERE job_id=? AND task_idx=0", (jid5,)).fetchone()
        t1_row = self.store.conn.execute("SELECT state FROM tasks WHERE job_id=? AND task_idx=1", (jid5,)).fetchone()
        self.assertEqual(t0_row["state"], "leased")
        self.assertEqual(t1_row["state"], "pending")
        self.assertTrue(w5._drain_pending_spool(retries=0, allow_when_stopping=True))
        self.assertEqual(self.store.get_job_detail(jid5)["status"], "INVALID")

        # --- P1-03, P1-04, P2-05, P2-06: Lease trust snapshot, idempotent community fault, consec reset, summary preserve ---
        # 1) Trusted lease retried with auth_trust_level='community' MUST still invalidate (P1-03)!
        jid3 = self.store.create_sprt_job(
            {
                "name": "r1-trust-snapshot",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 4,
                "no_nnue": True,
            }
        )["job_id"]
        c_tr = self.store.claim_tasks("w-mig", max_tasks=1, max_threads=1, auth_trust_level="trusted")
        r_mig = self.store.submit_results(
            "w-mig",
            jid3,
            [{"task_idx": c_tr["tasks"][0]["task_idx"], "lease_epoch": c_tr["tasks"][0]["lease_epoch"], "fault": "real crash"}],
            auth_trust_level="community",
        )
        self.assertEqual(r_mig["job_status"], "INVALID")

        # 2) Community fault retry idempotency (P1-04), consec_faults reset (P2-06), summary preservation (P2-05)
        jid4 = self.store.create_sprt_job(
            {
                "name": "r1-comm-idem",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "strict",
                "no_nnue": True,
            }
        )["job_id"]
        self.store.upsert_worker_heartbeat(
            {"worker_id": "w-comm-r1", "name": "c1", "platform": "Linux", "arch": "x86_64", "max_threads": 2, "slots": 2},
            auth_contributor="carol",
            auth_trust_level="community",
        )
        c_cm = self.store.claim_tasks("w-comm-r1", max_tasks=1, max_threads=2, auth_contributor="carol", auth_trust_level="community")
        t_cm = c_cm["tasks"][0]
        flt_payload = [{"task_idx": t_cm["task_idx"], "lease_epoch": t_cm["lease_epoch"], "fault": "glitch"}]
        first_sub = self.store.submit_results("w-comm-r1", jid4, flt_payload, auth_contributor="carol", auth_trust_level="community")
        self.assertEqual(first_sub["accepted"], 1)
        for _ in range(5):
            dup_sub = self.store.submit_results("w-comm-r1", jid4, flt_payload, auth_contributor="carol", auth_trust_level="community")
            self.assertEqual(dup_sub["accepted"], 0)
            self.assertEqual(dup_sub["duplicates"], 1)
        w_row = self.store.conn.execute("SELECT fault_count, consec_faults FROM workers WHERE worker_id='w-comm-r1'").fetchone()
        self.assertEqual(int(w_row["fault_count"]), 1)
        self.assertEqual(int(w_row["consec_faults"]), 1)

        # Clean submission resets consec_faults to 0 while preserving community_faults in SPRT summary (P2-05 & P2-06)!
        c_ok = self.store.claim_tasks("w-comm-r1", max_tasks=1, max_threads=2, auth_contributor="carol", auth_trust_level="community")
        self.store.submit_results(
            "w-comm-r1",
            jid4,
            [make_git_result(c_ok["tasks"][0]["task_idx"], c_ok["tasks"][0]["lease_epoch"])],
            auth_contributor="carol",
            auth_trust_level="community",
        )
        w_row2 = self.store.conn.execute("SELECT fault_count, consec_faults FROM workers WHERE worker_id='w-comm-r1'").fetchone()
        self.assertEqual(int(w_row2["fault_count"]), 1)
        self.assertEqual(int(w_row2["consec_faults"]), 0)
        self.assertEqual(self.store.get_job_detail(jid4)["community_faults"], 1)

        # Even if job later enters strict draining, replaying the already-handled community fault returns duplicates & NEVER invalidates!
        c_rest = self.store.claim_tasks("w-tr2", max_tasks=53, max_threads=2)
        self.store.submit_results("w-tr2", jid4, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in c_rest["tasks"][:-1]])
        self.assertEqual(self.store.get_job_detail(jid4)["status"], "draining")
        dup_drain = self.store.submit_results("w-comm-r1", jid4, flt_payload, auth_contributor="carol", auth_trust_level="community")
        self.assertEqual(dup_drain["duplicates"], 1)
        self.assertEqual(self.store.get_job_detail(jid4)["status"], "draining")
        self.store.cancel_job(jid4)

        # --- P2-03: active_seconds capped at lease expiry when checked 1 hour later ---
        jid_act = self.store.create_sprt_job(
            {
                "name": "r1-active-cap",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 4,
                "lease_ttl_s": 60.0,
                "no_nnue": True,
            }
        )["job_id"]
        self.store.claim_tasks("w-act", max_tasks=1, max_threads=1)
        now_t = time.time()
        with self.store._tx():
            # Pretend claim started 3660s ago and lease expired 3600s ago (only 60s of active lease!)
            self.store.conn.execute(
                "UPDATE jobs SET last_active_at=?, active_seconds=0.0 WHERE job_id=?",
                (now_t - 3660.0, jid_act),
            )
            self.store.conn.execute(
                "UPDATE tasks SET lease_expires_at=? WHERE job_id=? AND state='leased'",
                (now_t - 3600.0, jid_act),
            )
        det_act = self.store.get_job_detail(jid_act)
        self.assertLessEqual(det_act["active_seconds"], 65.0)
        self.assertGreaterEqual(det_act["active_seconds"], 55.0)
        self.store.cancel_job(jid_act)

        # --- P2-04: External-engine compatibility check honors local_bin_digests from heartbeat ---
        ext_sha = "a" * 64
        jid_ext = self.store.create_sprt_job(
            {
                "name": "r1-ext-compat",
                "preset": "stc",
                "base_kind": "external",
                "base_ref": "ext-a",
                "base_allowed_sha256": {"*": [ext_sha]},
                "cand_kind": "external",
                "cand_ref": "ext-b",
                "cand_allowed_sha256": {"*": [ext_sha]},
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 2,
                "no_nnue": True,
            }
        )["job_id"]
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-no-ext",
                "name": "no-ext",
                "platform": "Linux",
                "arch": "x86_64",
                "max_threads": 4,
                "slots": 4,
                "capabilities": list(mc.WORKER_CAPABILITIES),
                "has_nnue": False,
                "local_bin_digests": {},
            }
        )
        self.assertEqual(self.store.get_job_detail(jid_ext)["compatible_online_workers"], 0)
        self.store.upsert_worker_heartbeat(
            {
                "worker_id": "w-has-ext",
                "name": "has-ext",
                "platform": "Linux",
                "arch": "x86_64",
                "max_threads": 4,
                "slots": 4,
                "capabilities": list(mc.WORKER_CAPABILITIES),
                "has_nnue": False,
                "local_bin_digests": {"ext-a": ext_sha, "ext-b": ext_sha},
            }
        )
        self.assertEqual(self.store.get_job_detail(jid_ext)["compatible_online_workers"], 1)
        self.store.cancel_job(jid_ext)

        # --- P2-02: --draining-policy elastic fails fast against older Coordinator lacking elastic_draining ---
        orig_http = mc.http_json

        def fake_old_health(srv_url: str, path: str, *a: Any, **kw: Any) -> dict[str, Any]:
            if path == "/api/health":
                return {"ok": True, "protocol_version": 2, "capabilities": ["pinned_reference_nps"]}
            return orig_http(srv_url, path, *a, **kw)

        mc.http_json = fake_old_health  # type: ignore[assignment]
        try:
            with self.assertRaises(RuntimeError) as cap_err:
                mc.ensure_coordinator_supports_rule(
                    self.url, "freestyle", self.token, extra_caps=("pinned_reference_nps", "elastic_draining")
                )
            self.assertIn("elastic_draining", str(cap_err.exception))
        finally:
            mc.http_json = orig_http  # type: ignore[assignment]

        # --- P2-07: Non-ASCII weight filename downloads cleanly without UnicodeEncodeError ---
        wdir_utf8 = self.tmp_path / "weights_utf8"
        wdir_utf8.mkdir()
        utf8_weight = wdir_utf8 / "五子棋权重_v1.bin.lz4"
        utf8_weight.write_bytes(b"utf8-weight-bytes-123456")
        utf8_sha = mt.sha256_file(utf8_weight).lower()
        u_store = mc.ClusterStore(self.tmp_path / "utf8_w.db", repo_dir=REPO_ROOT, weights_dirs=[wdir_utf8])
        u_srv = mc.ClusterHTTPServer(("127.0.0.1", 0), u_store, token=self.token)
        u_url = f"http://127.0.0.1:{u_srv.server_address[1]}"
        ut = threading.Thread(target=u_srv.serve_forever, daemon=True)
        ut.start()
        try:
            w_u = make_worker("w-utf8-sync", u_url, self.token, sync_weights=True)
            self.assertEqual(w_u._sync_weights_from_coordinator(), 1)
            self.assertIn(utf8_sha, w_u.nnue_by_sha)
            # Tampered bytes -> rejected by SHA-256 verification!
            utf8_weight.write_bytes(b"tampered-bytes")
            w_u2 = make_worker("w-utf8-bad", u_url, self.token, sync_weights=True)
            self.assertEqual(w_u2._sync_weights_from_coordinator(), 0)
            self.assertNotIn(utf8_sha, w_u2.nnue_by_sha)
        finally:
            u_srv.shutdown()
            u_srv.server_close()
            u_store.close()

        # --- R2 P1-01: Legacy worker without 'pause_resume' cap gets 'running' on paused submit ---
        jid_leg = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "r2-legacy-worker-pause",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 4,
                "no_nnue": True,
            },
            token=self.token,
        )["job_id"]
        legacy_caps = [c for c in mc.WORKER_CAPABILITIES if c != "pause_resume"]
        mc.http_json(
            self.url,
            "/api/workers/heartbeat",
            "POST",
            {"worker_id": "w-legacy-old", "name": "legacy-old", "platform": "Linux", "arch": "x86_64", "max_threads": 2, "slots": 2},
            token=self.token,
        )
        cl_leg = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": "w-legacy-old", "max_tasks": 2, "max_threads": 2, "has_nnue": False, "capabilities": legacy_caps},
            token=self.token,
        )
        mc.http_json(self.url, f"/api/jobs/{jid_leg}/pause", "POST", {}, token=self.token)
        sub_leg = mc.http_json(
            self.url,
            "/api/tasks/submit",
            "POST",
            {
                "worker_id": "w-legacy-old",
                "job_id": jid_leg,
                "results": [make_git_result(cl_leg["tasks"][0]["task_idx"], cl_leg["tasks"][0]["lease_epoch"])],
            },
            token=self.token,
        )
        # Legacy worker receives 'running' (never poisons _cancel_jobs), while DB stays 'paused'!
        self.assertEqual(sub_leg["job_status"], "running")
        self.assertEqual(mc.http_json(self.url, f"/api/jobs/{jid_leg}")["status"], "paused")
        self.store.cancel_job(jid_leg)

        # --- R2 P1-02: Dual-worker race (Worker A pushes paused strict SPRT -> draining before Worker B releases task 54) ---
        jid_race = mc.http_json(
            self.url,
            "/api/jobs",
            "POST",
            {
                "kind": "sprt",
                "name": "r2-dual-worker-pause-drain-race",
                "preset": "stc",
                "elo1": 20.0,
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "min_pairs": 20,
                "max_pairs": 60,
                "batch_size": 30,
                "draining_policy": "strict",
                "no_nnue": True,
            },
            token=self.token,
        )["job_id"]
        pre_r = self.store.claim_tasks("w-seed-r2", max_tasks=52, max_threads=2)
        self.store.submit_results("w-seed-r2", jid_race, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in pre_r["tasks"]])
        cl_a = self.store.claim_tasks("w-race-A", max_tasks=1, max_threads=1)
        w_b = make_worker("w-race-B", self.url, self.token, max_threads=1, slots=1)
        w_b._send_heartbeat()
        cl_b_race = mc.http_json(
            self.url,
            "/api/tasks/claim",
            "POST",
            {"worker_id": w_b.worker_id, "max_tasks": 2, "max_threads": 1, "has_nnue": False, "capabilities": list(mc.WORKER_CAPABILITIES)},
            token=self.token,
        )
        self.assertEqual(len(cl_b_race["tasks"]), 2)
        race_plays = {"n": 0}
        win_moves_b = ["7,7", "6,6", "7,8", "6,7", "7,9", "6,8", "7,10", "6,9", "7,11"]
        win_moves_w = ["7,7", "6,6", "8,8", "6,7", "8,9", "6,8", "8,10", "6,9", "9,9", "6,10"]

        def fake_play_race_b(**kwargs: Any) -> dict[str, Any]:
            race_plays["n"] += 1
            if race_plays["n"] == 1:
                # Admin pauses; B receives pause_jobs; THEN Worker A submits pair 52 pushing job into STRICT draining!
                mc.http_json(self.url, f"/api/jobs/{jid_race}/pause", "POST", {}, token=self.token)
                w_b._send_heartbeat()
                self.assertIn(jid_race, w_b._paused_jobs)
                r_a = self.store.submit_results(
                    "w-race-A", jid_race, [make_git_result(cl_a["tasks"][0]["task_idx"], cl_a["tasks"][0]["lease_epoch"])]
                )
                self.assertEqual(r_a["job_status"], "draining")
            return {
                "game_cand_black": {"winner": "black", "end": "win", "forfeit": None, "plies": 9, "moves": win_moves_b, "search": []},
                "game_cand_white": {"winner": "white", "end": "win", "forfeit": None, "plies": 10, "moves": win_moves_w, "search": []},
                "cand_wins": 2, "draws": 0, "cand_losses": 0, "pair_bin": 4,
            }

        mt.play_opening_pair = fake_play_race_b  # type: ignore[assignment]
        try:
            w_b._execute_batch(cl_b_race["job"], cl_b_race["tasks"])
        finally:
            mt.play_opening_pair = orig_play_pair  # type: ignore[assignment]
        # Worker B kept & verified task 54 instead of releasing onto strict draining -> H1_ACCEPTED!
        self.assertEqual(race_plays["n"], 2)
        self.assertEqual(mc.http_json(self.url, f"/api/jobs/{jid_race}")["status"], "H1_ACCEPTED")

        # --- R2 P2-03: Draining active_seconds capped at lease expiry for BOTH strict and elastic ---
        for pol in ("strict", "elastic"):
            jid_dr_act = self.store.create_sprt_job(
                {
                    "name": f"r2-drain-act-{pol}",
                    "preset": "stc",
                    "elo1": 20.0,
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_B,
                    "mode": "movetime",
                    "openings": str(book),
                    "min_pairs": 20,
                    "max_pairs": 60,
                    "batch_size": 30,
                    "lease_ttl_s": 60.0,
                    "draining_policy": pol,
                    "no_nnue": True,
                }
            )["job_id"]
            d1 = self.store.claim_tasks("w-da1", max_tasks=30, max_threads=2)
            d2 = self.store.claim_tasks("w-da2", max_tasks=24, max_threads=2)
            self.store.submit_results("w-da1", jid_dr_act, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in d1["tasks"]])
            r_da = self.store.submit_results("w-da2", jid_dr_act, [make_git_result(t["task_idx"], t["lease_epoch"]) for t in d2["tasks"][:-1]])
            self.assertEqual(r_da["job_status"], "draining")
            now_da = time.time()
            with self.store._tx():
                self.store.conn.execute(
                    "UPDATE jobs SET last_active_at=?, active_seconds=0.0 WHERE job_id=?",
                    (now_da - 3660.0, jid_dr_act),
                )
                self.store.conn.execute(
                    "UPDATE tasks SET lease_expires_at=? WHERE job_id=? AND state='leased'",
                    (now_da - 3600.0, jid_dr_act),
                )
            det_da = self.store.get_job_detail(jid_dr_act)
            self.assertEqual(det_da["status"], "INVALID" if pol == "strict" else "H1_ACCEPTED")
            self.assertLessEqual(det_da["active_seconds"], 65.0)
            self.assertGreaterEqual(det_da["active_seconds"], 55.0)

        # --- R2 P2-06: Mixed batch [clean, fault*5] yields consec_faults=5 and triggers quarantine ---
        jid_mix = self.store.create_sprt_job(
            {
                "name": "r2-mixed-batch-consec",
                "preset": "stc",
                "base_ref": COMMIT_A,
                "cand_ref": COMMIT_B,
                "mode": "movetime",
                "openings": str(book),
                "max_pairs": 10,
                "batch_size": 6,
                "no_nnue": True,
            }
        )["job_id"]
        self.store.upsert_worker_heartbeat(
            {"worker_id": "w-mix-comm", "name": "mix-c", "platform": "Linux", "arch": "x86_64", "max_threads": 6, "slots": 6},
            auth_contributor="dave",
            auth_trust_level="community",
        )
        cl_mix = self.store.claim_tasks("w-mix-comm", max_tasks=6, max_threads=6, auth_contributor="dave", auth_trust_level="community")
        self.assertEqual(len(cl_mix["tasks"]), 6)
        mixed_batch = [make_git_result(cl_mix["tasks"][0]["task_idx"], cl_mix["tasks"][0]["lease_epoch"])] + [
            {"task_idx": t["task_idx"], "lease_epoch": t["lease_epoch"], "fault": f"mix-fault-{i}"}
            for i, t in enumerate(cl_mix["tasks"][1:])
        ]
        self.store.submit_results("w-mix-comm", jid_mix, mixed_batch, auth_contributor="dave", auth_trust_level="community")
        w_mix_row = self.store.conn.execute(
            "SELECT fault_count, consec_faults FROM workers WHERE worker_id='w-mix-comm'"
        ).fetchone()
        self.assertEqual(int(w_mix_row["fault_count"]), 5)
        self.assertEqual(int(w_mix_row["consec_faults"]), 5)
        self.assertTrue(
            self.store.claim_tasks("w-mix-comm", max_tasks=1, max_threads=6, auth_contributor="dave", auth_trust_level="community").get("quarantined")
        )
        self.store.cancel_job(jid_mix)

    def test_nodestime_capability_spsa_and_followup_e2e(self) -> None:
        """Verify nodestime capability gating, SPSA + auto-STC wall-clock handoff, worker skipping NPS probe, and CLI ergonomics."""
        # 1. /api/health advertises 'nodestime'.
        health = mc.http_json(self.url, "/api/health", "GET", None, self.token)
        self.assertIn("nodestime", health["capabilities"])

        stc_book = write_tiny_openings(self.tmp_path / "nt_stc_book.json", 6)

        # 2. Reject invalid nodestime configurations (non-clock mode, raw base_opts, tuning nodestime itself).
        with self.assertRaisesRegex(ValueError, "requires mode='clock'"):
            self.store.create_spsa_job({
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "movetime",
                "nodestime": 450,
                "openings": str(stc_book),
                "params": [{"name": "TimeMovesToGo", "initial": 28, "min": 10, "max": 60, "step": 4}],
                "total_batches": 1,
                "pairs_per_batch": 1,
            })
        with self.assertRaisesRegex(ValueError, "nodestime"):
            self.store.create_spsa_job({
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "clock",
                "tc": "10+0.1",
                "base_opts": {"nodestime": 450},
                "openings": str(stc_book),
                "params": [{"name": "TimeMovesToGo", "initial": 28, "min": 10, "max": 60, "step": 4}],
                "total_batches": 1,
                "pairs_per_batch": 1,
            })
        with self.assertRaisesRegex(ValueError, "forbidden"):
            mc.normalize_spsa_params([{"name": "nodestime", "initial": 450, "min": 100, "max": 1000, "step": 50}])

        # 3. Create nodestime SPSA job via CLI submit-spsa WITHOUT explicit --mode clock or --tc (auto-inferred, preserves 10+0.1 default!).
        cli_args = mc.build_parser().parse_args([
            "submit-spsa",
            "--server", self.url,
            "--token", self.token,
            "--repo", str(REPO_ROOT),
            "--name", "cli-nodestime-time-spsa",
            "--engine-ref", COMMIT_A,
            "--no-nnue",
            "--group", "time",
            "--nodestime", "500",
            "--openings", str(stc_book),
            "--total-batches", "2",
            "--pairs-per-batch", "1",
            "--auto-stc",
            "--stc-openings", str(stc_book),
            "--stc-max-pairs", "4",
        ])
        with patch("builtins.print"):
            rc = mc.cmd_submit_spsa(cli_args)
        self.assertEqual(rc, 0)
        ov = mc.http_json(self.url, "/api/overview")
        spsa_job = next(j for j in ov["jobs"] if j["name"] == "cli-nodestime-time-spsa")
        spsa_jid = spsa_job["job_id"]
        det0 = self.store.get_job_detail(spsa_jid)
        self.assertEqual(det0["config"]["mode"], "clock")
        self.assertEqual(det0["config"]["tc"], "10+0.1")  # P2-01: matches existing clock SPSA default!
        self.assertEqual(det0["config"]["nodestime"], 500)
        self.assertNotIn("reference_nps", det0["config"])
        self.assertIn("nodestime=500", mc.format_budget_label(det0["config"]))

        # Re-opening DB must NOT backfill LEGACY_REFERENCE_NPS onto nodestime jobs!
        reopened = mc.ClusterStore(self.store.db_path, repo_dir=REPO_ROOT)
        try:
            det_re = reopened.get_job_detail(spsa_jid)
            self.assertNotIn("reference_nps", det_re["config"])
            self.assertEqual(det_re["config"]["nodestime"], 500)
        finally:
            reopened.close()

        # 3b. [Astra R1 P1-01] SQLite rollback triggers block BOTH wall-clock result injection AND reference_nps config backfill!
        with self.assertRaises(mc.sqlite3.IntegrityError):
            with self.store._tx():
                bad_cfg = {**det0["config"], "reference_nps": 1016000}
                self.store.conn.execute(
                    "UPDATE jobs SET config_json=? WHERE job_id=?",
                    (json.dumps(bad_cfg), spsa_jid),
                )
        with self.assertRaises(mc.sqlite3.IntegrityError):
            with self.store._tx():
                self.store.conn.execute(
                    "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=0",
                    (json.dumps({"wins": 1, "draws": 0, "losses": 1, "tc_scale": 2.0, "worker_nps": 500000}), spsa_jid),
                )

        # Defense-in-depth startup audit invalidates a pre-contaminated nodestime DB on upgrade.
        tamper_db = self.tmp_path / "nt_tamper.db"
        tstore = mc.ClusterStore(tamper_db, repo_dir=REPO_ROOT)
        try:
            tjid = tstore.create_spsa_job({
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "clock",
                "tc": "10+0.1",
                "nodestime": 450,
                "openings": str(stc_book),
                "params": [{"name": "TimeMovesToGo", "initial": 28, "min": 10, "max": 60, "step": 4}],
                "total_batches": 1,
                "pairs_per_batch": 1,
            })["job_id"]
            with tstore._tx():
                tstore.conn.execute("DROP TRIGGER IF EXISTS trg_tasks_require_nodestime_result")
                tstore.conn.execute(
                    "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=0",
                    (json.dumps({"wins": 1, "draws": 0, "losses": 1, "tc_scale": 2.0}), tjid),
                )
        finally:
            tstore.close()
        tstore_reopen = mc.ClusterStore(tamper_db, repo_dir=REPO_ROOT)
        try:
            self.assertEqual(tstore_reopen.get_job_detail(tjid)["status"], "INVALID")
        finally:
            tstore_reopen.close()

        # 3c. [Astra R1 P1-03] submit-batch MUST check nested follow_up nodestime capability BEFORE first POST!
        nested_manifest = self.tmp_path / "nested_nt_followup.json"
        nested_manifest.write_text(
            json.dumps({
                "jobs": [{
                    "kind": "spsa",
                    "name": "wall-spsa-to-nt-sprt",
                    "engine_ref": COMMIT_A,
                    "no_nnue": True,
                    "mode": "clock",
                    "tc": "10+0.1",
                    "openings": str(stc_book),
                    "group": "time",
                    "total_batches": 1,
                    "pairs_per_batch": 1,
                    "follow_up": {
                        "preset": "stc",
                        "mode": "clock",
                        "nodestime": "auto",
                        "max_pairs": 4,
                        "openings": str(stc_book),
                    },
                }]
            }),
            encoding="utf-8",
        )
        post_seen: list[str] = []
        orig_http_b = mc.http_json

        def coord_without_nodestime(server, path, method="GET", payload=None, token=None, timeout=30.0):
            if path == "/api/health":
                return {
                    "ok": True,
                    "protocol_version": 2,
                    "capabilities": [c for c in mc.COORDINATOR_CAPABILITIES if c != "nodestime"],
                }
            if method == "POST":
                post_seen.append(path)
            return orig_http_b(server, path, method, payload, token, timeout)

        batch_args = mc.build_parser().parse_args([
            "submit-batch", "--server", self.url, "--token", self.token,
            "--repo", str(REPO_ROOT), "--manifest", str(nested_manifest),
        ])
        with patch.object(mc, "http_json", side_effect=coord_without_nodestime):
            with self.assertRaisesRegex(RuntimeError, "nodestime"):
                mc.cmd_submit_batch(batch_args)
        self.assertEqual(post_seen, [], "P1-03: submit-batch must abort before first POST when Coordinator lacks nodestime")

        # 3d. [Astra R2-P1-01] Shared defaults.follow_up.nodestime='auto' must resolve independently per job
        #     (classical -> 1280, NNUE -> 450) in BOTH submission orders without mutating defaults!
        fake_nnue_sha = "f" * 64
        for order_name, job_list in (
            (
                "classical_first",
                [
                    {"kind": "spsa", "name": "cl-first", "engine_ref": COMMIT_A, "no_nnue": True, "mode": "clock", "openings": str(stc_book), "group": "time", "total_batches": 1, "pairs_per_batch": 1},
                    {"kind": "spsa", "name": "nn-second", "engine_ref": COMMIT_A, "no_nnue": False, "nnue_sha256": fake_nnue_sha, "mode": "clock", "openings": str(stc_book), "group": "time", "total_batches": 1, "pairs_per_batch": 1},
                ],
            ),
            (
                "nnue_first",
                [
                    {"kind": "spsa", "name": "nn-first", "engine_ref": COMMIT_A, "no_nnue": False, "nnue_sha256": fake_nnue_sha, "mode": "clock", "openings": str(stc_book), "group": "time", "total_batches": 1, "pairs_per_batch": 1},
                    {"kind": "spsa", "name": "cl-second", "engine_ref": COMMIT_A, "no_nnue": True, "mode": "clock", "openings": str(stc_book), "group": "time", "total_batches": 1, "pairs_per_batch": 1},
                ],
            ),
        ):
            mf_path = self.tmp_path / f"shared_fu_{order_name}.json"
            mf_path.write_text(
                json.dumps({
                    "defaults": {
                        "follow_up": {
                            "preset": "stc",
                            "mode": "clock",
                            "nodestime": "auto",
                            "max_pairs": 4,
                            "openings": str(stc_book),
                        }
                    },
                    "jobs": job_list,
                }),
                encoding="utf-8",
            )
            dry_buf = io.StringIO()
            dry_args = mc.build_parser().parse_args([
                "submit-batch", "--server", self.url, "--token", self.token,
                "--repo", str(REPO_ROOT), "--manifest", str(mf_path), "--dry-run",
            ])
            with patch("sys.stdout", dry_buf):
                self.assertEqual(mc.cmd_submit_batch(dry_args), 0)
            dry_jobs = json.loads(dry_buf.getvalue())["jobs"]
            by_name_nt = {j["name"]: j["follow_up"]["nodestime"] for j in dry_jobs}
            for jn, nt_val in by_name_nt.items():
                exp_nt = mt.REFERENCE_NPS["classical"] // 1000 if jn.startswith("cl-") else mt.REFERENCE_NPS["nnue"] // 1000
                self.assertEqual(nt_val, exp_nt, f"R2-P1-01 ({order_name}): {by_name_nt}")

        # 3e. [Astra R2-P1-02] SQLite INSERT trigger & startup audit protect parent follow_up.nodestime against Coordinator rollback!
        fu_db = self.tmp_path / "nt_followup_rollback.db"
        fustore = mc.ClusterStore(fu_db, repo_dir=REPO_ROOT)
        try:
            parent_jid = fustore.create_spsa_job({
                "engine_ref": COMMIT_A,
                "no_nnue": True,
                "mode": "clock",
                "tc": "10+0.1",
                "openings": str(stc_book),
                "params": [{"name": "TimeMovesToGo", "initial": 28, "min": 10, "max": 60, "step": 4}],
                "total_batches": 1,
                "pairs_per_batch": 1,
                "follow_up": {
                    "kind": "sprt",
                    "preset": "stc",
                    "mode": "clock",
                    "nodestime": "auto",
                    "max_pairs": 2,
                    "openings": str(stc_book),
                },
            })["job_id"]
            bad_child_cfg = {
                "preset": "stc",
                "rule": "freestyle",
                "use_nnue": False,
                "mode": "clock",
                "tc": "20+0.2",
                "reference_nps": 1280000,
                "parent_job_id": parent_jid,
                "base_opts": {"Threads": 1, "Hash": 32},
                "cand_opts": {"Threads": 1, "Hash": 32},
            }
            # Trigger blocks downgraded wall-clock child insertion directly!
            with self.assertRaises(mc.sqlite3.IntegrityError):
                with fustore._tx():
                    fustore.conn.execute(
                        "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, config_json, summary_json) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("child-downgraded", "bad-child", "sprt", "queued", 1, 1, 1.0, json.dumps(bad_child_cfg), "{}"),
                    )
            # And if inserted while trigger was absent, startup audit marks the downgraded child INVALID!
            with fustore._tx():
                fustore.conn.execute("DROP TRIGGER IF EXISTS trg_jobs_require_followup_nodestime_match")
                fustore.conn.execute(
                    "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, config_json, summary_json) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    ("child-downgraded", "bad-child", "sprt", "queued", 1, 1, 1.0, json.dumps(bad_child_cfg), "{}"),
                )
        finally:
            fustore.close()
        fustore_re = mc.ClusterStore(fu_db, repo_dir=REPO_ROOT)
        try:
            row_ch = fustore_re.conn.execute(
                "SELECT status, fault_reason FROM jobs WHERE job_id=?",
                ("child-downgraded",),
            ).fetchone()
            self.assertEqual(row_ch["status"], "INVALID")
            self.assertIn("follow_up.nodestime", row_ch["fault_reason"])
        finally:
            fustore_re.close()

        # 4. Capability gating: worker lacking 'nodestime' cannot claim it.
        legacy_caps = [c for c in mc.WORKER_CAPABILITIES if c != "nodestime"]
        cl_leg = self.store.claim_tasks(
            "w-no-nt", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=legacy_caps
        )
        self.assertIsNone(cl_leg["job"])

        # 5. [Astra R1 P2-02] Bidirectional result identity checks (missing nodestime, tc_scale!=1, worker_nps!=0, or stray nodestime on wall-clock job).
        cl_chk = self.store.claim_tasks(
            "w-nt-chk", max_tasks=1, max_threads=1, has_nnue=False, worker_capabilities=list(mc.WORKER_CAPABILITIES)
        )
        self.assertEqual(cl_chk["job"]["job_id"], spsa_jid)
        t0 = cl_chk["tasks"][0]
        base_res = {
            "task_idx": t0["task_idx"],
            "lease_epoch": t0["lease_epoch"],
            "pair_idx": t0["pair_idx"],
            "matchup_id": 0,
            "opening_id": t0["opening_id"],
            "rule": "freestyle",
            "spsa_pairs": 1,
            "wins": 1,
            "draws": 0,
            "losses": 1,
            "win_adjudication": dict(mt.DEFAULT_WIN_ADJUDICATION),
            "forfeit": None,
            "base_sha256": "a" * 64,
            "cand_sha256": "a" * 64,
            "base_source": f"git:{COMMIT_A}",
            "cand_source": f"git:{COMMIT_A}",
            "base_nnue_mode": "classical",
            "cand_nnue_mode": "classical",
        }
        for bad_variant in (
            dict(base_res),  # missing nodestime
            {**base_res, "nodestime": 500, "tc_scale": 2.0, "worker_nps": 0},  # scaled tc_scale
            {**base_res, "nodestime": 500, "tc_scale": 1.0, "worker_nps": 640000},  # nonzero worker_nps
            {**base_res, "nodestime": 500, "tc_scale": 1.0, "worker_nps": 0, "reference_nps": 450000},  # reference_nps
        ):
            with self.assertRaises(ValueError):
                self.store.submit_results("w-nt-chk", spsa_jid, [bad_variant])
        self.store.release_tasks("w-nt-chk", spsa_jid)

        # Reverse direction: real wall-clock job rejects positive reported nodestime!
        with self.assertRaisesRegex(ValueError, "forbids reported nodestime"):
            mc.verify_reported_nodestime_identity(expected_nodestime=0, res={"nodestime": 450}, context="wall-job")

        # 6. [Astra R1 P3-01] ClusterWorker E2E WITHOUT --no-tc-scaling and with a real rejudge-verified 5-in-a-row game!
        dummy_bin = self.tmp_path / "dummy_nt_bin"
        dummy_bin.write_bytes(b"nt-bin")
        dummy_sha = mt.sha256_file(dummy_bin).lower()
        seen_play: list[dict[str, Any]] = []
        probe_nt_calls: list[int] = []

        def fake_play_nt(**kwargs: Any) -> dict[str, Any]:
            seen_play.append(dict(kwargs))
            op = kwargs["opening"]
            op_mvs = list(op["moves"])
            # op_mvs has 2 plies (B, W) -> Black plays row 0 (5-in-a-row win) and White plays row 14.
            tail = ["0,0", "0,14", "1,0", "1,14", "2,0", "2,14", "3,0", "3,14", "4,0"]
            seq = op_mvs + tail
            clk = {"black": 10000.0, "white": 10000.0}
            search_entries = []
            for k, mv in enumerate(tail):
                side = "black" if (len(op_mvs) + k) % 2 == 0 else "white"
                clk[side] = clk[side] - 1.0 + 100.0
                search_entries.append({
                    "depth": 8, "seldepth": 10, "score": 0, "bound": None,
                    "nodes": 500, "ms": 2.0, "virtual_ms": 1.0, "pv": [mv], "clock": clk[side],
                })
            g = {
                "winner": "black",
                "end": "five",
                "forfeit": None,
                "plies": len(seq),
                "opening_plies": len(op_mvs),
                "moves": seq,
                "search": search_entries,
            }
            w_chk, p_chk = mt.rejudge_game(g, op_mvs, draw_adj=None, rule="freestyle")
            assert w_chk == "black" and p_chk == [], (w_chk, p_chk)
            return {
                "pair_idx": kwargs["pair_idx"],
                "opening_id": op["id"],
                "opening_moves": op_mvs,
                "game_cand_black": g,
                "game_cand_white": g,
                "cand_wins": 1,
                "draws": 0,
                "cand_losses": 1,
                "pair_bin": 2,
            }

        # Explicitly do NOT pass --no-tc-scaling so normal wall-clock scaling is enabled -> proves nodestime branch skips _probe_worker_nps!
        w_args = mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token,
            "--name", "laptop-nt-worker", "--worker-id", "w-laptop-nt",
            "--work-dir", str(self.tmp_path / "w_nt_work"),
            "--nnue", "<internal>",
            "--max-threads", "1", "--slots", "1", "--poll", "0.02",
            "--idle-exit-seconds", "0.15",
        ])
        worker = mc.ClusterWorker(w_args)
        self.assertFalse(worker.no_tc_scaling)
        self.assertIn("nodestime", worker.capabilities)
        self.assertIn("pinned_reference_nps", worker.capabilities)
        # Also verify a --no-tc-scaling worker retains 'nodestime' capability.
        w_noscale = mc.ClusterWorker(mc.build_parser().parse_args([
            "worker", "--server", self.url, "--token", self.token,
            "--work-dir", str(self.tmp_path / "w_nt_noscale"),
            "--nnue", "<internal>", "--no-tc-scaling",
        ]))
        self.assertIn("nodestime", w_noscale.capabilities)

        worker.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
        worker._probe_worker_nps = lambda *a, **kw: (_ for _ in ()).throw(AssertionError("nodestime must skip wall-clock NPS probe"))  # type: ignore[assignment]

        def fake_supports_nt(_b, _o, nt):
            probe_nt_calls.append(nt)
            return True

        with (
            patch.object(mt, "supports_nodestime", side_effect=fake_supports_nt),
            patch.object(mt, "play_opening_pair", side_effect=fake_play_nt),
        ):
            worker.run()

        self.assertEqual(len(seen_play), 2)
        self.assertTrue(probe_nt_calls and all(v == 500 for v in probe_nt_calls))
        for call_kw in seen_play:
            self.assertEqual(call_kw["mode"], "clock")
            self.assertEqual(call_kw["nodestime"], 500)
            self.assertEqual(call_kw["tc_ms"], (10000.0, 100.0))
            self.assertGreaterEqual(call_kw["watchdog_s"], 300.0)

        det_done = self.store.get_job_detail(spsa_jid)
        self.assertEqual(det_done["status"], "COMPLETED")
        spawned_stc_id = det_done["spawned_job_id"]
        self.assertTrue(spawned_stc_id)
        stc_det = self.store.get_job_detail(spawned_stc_id)
        self.assertEqual(stc_det["config"]["mode"], "clock")
        self.assertNotIn("nodestime", stc_det["config"])
        self.assertEqual(stc_det["config"]["reference_nps"], mt.REFERENCE_NPS["classical"])
        self.store.cancel_job(spawned_stc_id)

    def test_cand_nnue_pin_validation_identity_and_sqlite_triggers(self) -> None:
        base_sha = "1" * 64
        cand_sha = "2" * 64
        base_b = "3" * 64
        base_w = "4" * 64
        cand_b = "5" * 64
        cand_w = "6" * 64

        # Identical cand == base normalizes cleanly to None (keeps legacy worker compatibility).
        self.assertEqual(
            mc.normalize_job_cand_nnue_pins(True, base_sha256=base_sha, cand_nnue_sha256_raw=base_sha),
            (None, None, None),
        )
        self.assertEqual(
            mc.normalize_job_cand_nnue_pins(
                True,
                base_black_sha256=base_b,
                base_white_sha256=base_w,
                cand_nnue_black_sha256_raw=base_b,
                cand_nnue_white_sha256_raw=base_w,
            ),
            (None, None, None),
        )
        # Distinct pins normalize cleanly.
        self.assertEqual(
            mc.normalize_job_cand_nnue_pins(True, base_sha256=base_sha, cand_nnue_sha256_raw=cand_sha.upper()),
            (cand_sha, None, None),
        )
        self.assertEqual(
            mc.normalize_job_cand_nnue_pins(
                True,
                base_black_sha256=base_b,
                base_white_sha256=base_w,
                cand_nnue_black_sha256_raw=cand_b,
                cand_nnue_white_sha256_raw=cand_w,
            ),
            (None, cand_b, cand_w),
        )
        # Validation failures.
        with self.assertRaises(ValueError):
            mc.normalize_job_cand_nnue_pins(False, cand_nnue_sha256_raw=cand_sha)
        with self.assertRaises(ValueError):
            mc.normalize_job_cand_nnue_pins(True, base_sha256=base_sha, cand_nnue_black_sha256_raw=cand_b, cand_nnue_white_sha256_raw=cand_w)
        with self.assertRaises(ValueError):
            mc.normalize_job_cand_nnue_pins(True, base_black_sha256=base_b, base_white_sha256=base_w, cand_nnue_sha256_raw=cand_sha)
        with self.assertRaises(ValueError):
            mc.normalize_job_cand_nnue_pins(True, base_black_sha256=base_b, base_white_sha256=base_w, cand_nnue_black_sha256_raw=cand_b)
        with self.assertRaises(ValueError):
            mc.normalize_job_cand_nnue_pins(True, base_sha256=base_sha, cand_nnue_sha256_raw="not-a-sha")
        # P2-01: explicit empty/blank candidate pin must fail closed (never silently drop A/B comparison).
        for empty_val in ("", "   "):
            with self.assertRaises(ValueError):
                mc.normalize_job_cand_nnue_pins(True, base_sha256=base_sha, cand_nnue_sha256_raw=empty_val)
            with self.assertRaises(ValueError):
                mc.resolve_cli_cand_nnue_pins(
                    argparse.Namespace(no_nnue=False, cand_nnue=empty_val),
                    base_sha256=base_sha,
                    base_black_sha256=None,
                    base_white_sha256=None,
                )
            with self.assertRaises(ValueError):
                mc.resolve_cli_cand_nnue_pins(
                    argparse.Namespace(no_nnue=False, cand_nnue_sha256=empty_val),
                    base_sha256=base_sha,
                    base_black_sha256=None,
                    base_white_sha256=None,
                )

        # P1-01: Coordinator must reject unresolved client-side cand_nnue* path fields (old submit-batch).
        jobs_before = self.store.conn.execute("SELECT COUNT(*) FROM jobs").fetchone()[0]
        for raw_field in ("cand_nnue", "cand_nnue_black", "cand_nnue_white"):
            with self.assertRaises(mc.HTTPClientError) as ctx_unres:
                mc.http_json(
                    self.url,
                    "/api/jobs",
                    "POST",
                    {
                        "kind": "sprt",
                        "name": "legacy-submit-batch-downgrade-guard",
                        "base_ref": COMMIT_A,
                        "cand_ref": COMMIT_A,
                        "mode": "movetime",
                        "openings": str(self.book),
                        "max_pairs": 4,
                        "nnue_sha256": base_sha,
                        raw_field: "candidate.bin.lz4",
                    },
                    token=self.token,
                )
            self.assertEqual(ctx_unres.exception.status_code, 400)
            self.assertIn(raw_field, ctx_unres.exception.body)
        jobs_after = self.store.conn.execute("SELECT COUNT(*) FROM jobs").fetchone()[0]
        self.assertEqual(jobs_after, jobs_before)

        # SPSA and Tournament must reject cand_nnue_*.
        with self.assertRaises(ValueError):
            self.store.create_spsa_job({
                "name": "bad-spsa-cand-nnue",
                "engine_ref": COMMIT_A,
                "mode": "movetime",
                "openings": str(self.book),
                "nnue_sha256": base_sha,
                "cand_nnue_sha256": cand_sha,
                "params": [{"name": "RazorBase", "init": 300, "min": 100, "max": 500, "step": 20}],
            })
        with self.assertRaises(ValueError):
            self.store.create_tournament_job({
                "name": "bad-tour-cand-nnue",
                "mode": "movetime",
                "openings": str(self.book),
                "nnue_sha256": base_sha,
                "cand_nnue_sha256": cand_sha,
                "participants": [
                    {"label": "a", "ref": COMMIT_A},
                    {"label": "b", "ref": COMMIT_B},
                ],
                "pairs_per_matchup": 2,
            })

        # verify_reported_nnue_identity: single & dual per-side checks.
        mc.verify_reported_nnue_identity(
            use_nnue=True,
            required_sha256=base_sha,
            required_cand_sha256=cand_sha,
            base_mode="nnue",
            base_sha256=base_sha,
            cand_mode="nnue",
            cand_sha256=cand_sha,
            context="single-ok",
        )
        # Swapped or identical weights must fail!
        for bad_b, bad_c in ((cand_sha, base_sha), (base_sha, base_sha), (cand_sha, cand_sha)):
            with self.assertRaises(ValueError):
                mc.verify_reported_nnue_identity(
                    use_nnue=True,
                    required_sha256=base_sha,
                    required_cand_sha256=cand_sha,
                    base_mode="nnue",
                    base_sha256=bad_b,
                    cand_mode="nnue",
                    cand_sha256=bad_c,
                    context="single-bad",
                )
        mc.verify_reported_nnue_identity(
            use_nnue=True,
            required_sha256=None,
            required_black_sha256=base_b,
            required_white_sha256=base_w,
            required_cand_black_sha256=cand_b,
            required_cand_white_sha256=cand_w,
            base_mode="nnue",
            base_sha256=None,
            base_black_sha256=base_b,
            base_white_sha256=base_w,
            cand_mode="nnue",
            cand_sha256=None,
            cand_black_sha256=cand_b,
            cand_white_sha256=cand_w,
            context="dual-ok",
        )
        with self.assertRaises(ValueError):
            mc.verify_reported_nnue_identity(
                use_nnue=True,
                required_sha256=None,
                required_black_sha256=base_b,
                required_white_sha256=base_w,
                required_cand_black_sha256=cand_b,
                required_cand_white_sha256=cand_w,
                base_mode="nnue",
                base_sha256=None,
                base_black_sha256=base_b,
                base_white_sha256=base_w,
                cand_mode="nnue",
                cand_sha256=None,
                cand_black_sha256=base_b,
                cand_white_sha256=cand_w,
                context="dual-bad",
            )

        # Direct SQLite trigger enforcement: reject mismatched cand_nnue task result and broken follow-up insert.
        job_out = self.store.create_sprt_job({
            "name": "trigger-cand-nnue",
            "base_ref": COMMIT_A,
            "cand_ref": COMMIT_A,
            "mode": "movetime",
            "openings": str(self.book),
            "max_pairs": 4,
            "nnue_sha256": base_sha,
            "cand_nnue_sha256": cand_sha,
        })
        jid = job_out["job_id"]
        self.assertEqual(job_out.get("cand_nnue_sha256"), cand_sha)
        # P3-01: SQLite trigger must reject mismatched cand_nnue even with empty "" or {} forfeit!
        for forfeit_val in (None, "", {}):
            bad_res_json = json.dumps({
                "base_nnue_mode": "nnue",
                "base_nnue_sha256": base_sha,
                "cand_nnue_mode": "nnue",
                "cand_nnue_sha256": base_sha,  # wrong! should be cand_sha
                **({"forfeit": forfeit_val} if forfeit_val is not None else {}),
            })
            with self.assertRaises(sqlite3.IntegrityError):
                self.store.conn.execute(
                    "UPDATE tasks SET state='done', result_json=? WHERE job_id=? AND task_idx=0",
                    (bad_res_json, jid),
                )
        # Follow-up trigger: inserting a child job referencing this parent without cand_nnue_sha256 must abort.
        bad_child_cfg = json.dumps({
            "parent_job_id": jid,
            "nnue_sha256": base_sha,
            "use_nnue": True,
        })
        with self.assertRaises(sqlite3.IntegrityError):
            self.store.conn.execute(
                "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, config_json, summary_json) "
                "VALUES ('sprt-bad-child', 'bad-child', 'sprt', 'queued', 1, 1, 1.0, ?, '{}')",
                (bad_child_cfg,),
            )

    def test_weight_artifact_upload_security_idempotency_and_dynamic_worker_sync(self) -> None:
        # 1. Server without --weights-dir rejects weight uploads cleanly with 400.
        w_file = self.tmp_path / "cand_v1.bin.lz4"
        w_file.write_bytes(b"MOMOKU_TEST_WEIGHT_V1_" * 128)
        with self.assertRaises(mc.HTTPClientError) as ctx_no_dir:
            mc.http_upload_weight(self.url, w_file, token=self.token)
        self.assertEqual(ctx_no_dir.exception.status_code, 400)
        self.assertIn("--weights-dir", ctx_no_dir.exception.body)

        # 2. Server WITH --weights-dir + separated admin & worker tokens.
        w_dir = self.tmp_path / "hosted_weights"
        w_dir.mkdir()
        admin_tok = "admin-upload-tok"
        worker_tok = "worker-readonly-tok"
        store2 = mc.ClusterStore(self.tmp_path / "upload_cluster.db", weights_dirs=[w_dir])
        srv2 = mc.ClusterHTTPServer(("127.0.0.1", 0), store2, admin_tok, worker_token=worker_tok)
        port2 = srv2.server_address[1]
        url2 = f"http://127.0.0.1:{port2}"
        t2 = threading.Thread(target=srv2.serve_forever, daemon=True)
        t2.start()
        try:
            health = mc.http_json(url2, "/api/health")
            self.assertIn("cand_nnue", health["capabilities"])
            self.assertIn("weight_upload", health["capabilities"])

            # Worker token MUST NOT be allowed to upload weights (403 Forbidden).
            with self.assertRaises(mc.HTTPClientError) as ctx_forbid:
                mc.http_upload_weight(url2, w_file, token=worker_tok)
            self.assertEqual(ctx_forbid.exception.status_code, 403)

            # Path traversal / bad extension / SHA mismatch rejected (400).
            for bad_name, bad_sha in (("../escape.bin.lz4", None), ("bad.txt", None), ("ok.bin.lz4", "0" * 64)):
                req = urlrequest.Request(
                    url2 + "/api/artifacts/weights",
                    data=b"abc",
                    headers={
                        "Authorization": f"Bearer {admin_tok}",
                        "Content-Type": "application/octet-stream",
                        "Content-Length": "3",
                        "X-Weight-Filename": bad_name,
                        **({"X-Content-SHA256": bad_sha} if bad_sha else {}),
                    },
                    method="POST",
                )
                with self.assertRaises(urlerror.HTTPError) as ctx_bad:
                    urlrequest.urlopen(req, timeout=5)
                self.assertEqual(ctx_bad.exception.code, 400)

            # Admin upload succeeds (created), second identical upload is idempotent (already_present=True).
            up1 = mc.http_upload_weight(url2, w_file, token=admin_tok)
            self.assertFalse(up1["already_present"])
            self.assertEqual(up1["filename"], "cand_v1.bin.lz4")
            sha1 = up1["sha256"]
            up1_dup = mc.http_upload_weight(url2, w_file, token=admin_tok)
            self.assertTrue(up1_dup["already_present"])
            self.assertEqual(up1_dup["sha256"], sha1)

            # Filename collision with DIFFERENT bytes must disambiguate instead of clobbering existing file!
            w_file_v2_same_name = self.tmp_path / "subdir" / "cand_v1.bin.lz4"
            w_file_v2_same_name.parent.mkdir()
            w_file_v2_same_name.write_bytes(b"MOMOKU_TEST_WEIGHT_V2_DIFFERENT_" * 128)
            up2 = mc.http_upload_weight(url2, w_file_v2_same_name, token=admin_tok)
            self.assertFalse(up2["already_present"])
            self.assertNotEqual(up2["sha256"], sha1)
            self.assertNotEqual(up2["filename"], "cand_v1.bin.lz4")
            self.assertTrue((w_dir / "cand_v1.bin.lz4").is_file())
            self.assertEqual(mt.sha256_file(w_dir / "cand_v1.bin.lz4").lower(), sha1)

            # Live worker with MOMOKU_SYNC_WEIGHTS=1 env (no --sync-weights CLI flag) detects new uploads via heartbeat!
            with patch.dict(os.environ, {"MOMOKU_SYNC_WEIGHTS": "1"}):
                w_args = mc.build_parser().parse_args([
                    "worker", "--server", url2, "--token", worker_tok,
                    "--name", "env-sync-w", "--worker-id", "w-env-sync",
                    "--work-dir", str(self.tmp_path / "w_env_sync"),
                    "--nnue", "<internal>", "--max-threads", "1", "--slots", "1",
                ])
                w = mc.ClusterWorker(w_args)
            self.assertTrue(w.sync_weights)
            self.assertIn("cand_nnue", w.capabilities)
            self.assertEqual(w._sync_weights_from_coordinator(), 2)
            self.assertIn(sha1, w.nnue_by_sha)
            self.assertIn(up2["sha256"], w.nnue_by_sha)
            w._send_heartbeat()
            self.assertFalse(w._weights_need_sync)

            # P2-02: if weight file mutates between pinning and upload, abort before creating job!
            mutating_w = self.tmp_path / "latest_ckpt.bin.lz4"
            mutating_w.write_bytes(b"CKPT_V1_" * 128)
            pinned_v1_sha = mt.sha256_file(mutating_w).lower()
            mutating_w.write_bytes(b"CKPT_V2_MUTATED_" * 128)
            with self.assertRaises(ValueError) as ctx_mut:
                mc.http_upload_weight(url2, mutating_w, token=admin_tok, expected_sha256=pinned_v1_sha)
            self.assertIn("changed before upload", str(ctx_mut.exception))
            self.assertNotIn(mt.sha256_file(mutating_w).lower(), {x["sha256"] for x in store2.list_weight_artifacts()})

            # Upload a 3rd weight while worker is alive -> next heartbeat marks _weights_need_sync = True!
            w_file_v3 = self.tmp_path / "cand_v3.bin.lz4"
            w_file_v3.write_bytes(b"MOMOKU_TEST_WEIGHT_V3_LIVE_" * 128)
            up3 = mc.http_upload_weight(url2, w_file_v3, token=admin_tok)
            w._send_heartbeat()
            self.assertTrue(w._weights_need_sync)
            self.assertEqual(w._sync_weights_from_coordinator(), 1)
            self.assertIn(up3["sha256"], w.nnue_by_sha)
            self.assertFalse(w._weights_need_sync)
        finally:
            srv2.shutdown()
            srv2.server_close()
            store2.close()

    def test_cand_nnue_sprt_gating_e2e_tamper_and_auto_ltc_propagation(self) -> None:
        w_dir = self.tmp_path / "e2e_weights"
        w_dir.mkdir()
        store2 = mc.ClusterStore(self.tmp_path / "cand_e2e.db", weights_dirs=[w_dir])
        srv2 = mc.ClusterHTTPServer(("127.0.0.1", 0), store2, self.token)
        port2 = srv2.server_address[1]
        url2 = f"http://127.0.0.1:{port2}"
        t2 = threading.Thread(target=srv2.serve_forever, daemon=True)
        t2.start()
        try:
            base_w = self.tmp_path / "official.bin.lz4"
            cand_w = self.tmp_path / "cf_m80_cf20.bin.lz4"
            base_w.write_bytes(b"OFFICIAL_BASE_WEIGHT_PAYLOAD_" * 200)
            cand_w.write_bytes(b"CANDIDATE_CF20_WEIGHT_PAYLOAD_" * 200)
            base_sha = mt.sha256_file(base_w).lower()
            cand_sha = mt.sha256_file(cand_w).lower()

            # Submit SPRT via CLI with --cand-nnue, --upload-weights, and --auto-ltc!
            submit_args = mc.build_parser().parse_args([
                "submit-sprt", "--server", url2, "--token", self.token,
                "--name", "cf20-vs-official",
                "--base-ref", COMMIT_A, "--cand-ref", COMMIT_A,
                "--nnue", str(base_w), "--cand-nnue", str(cand_w), "--upload-weights",
                "--mode", "movetime", "--movetime", "50",
                "--openings", str(self.book),
                "--elo0", "-200", "--elo1", "200", "--alpha", "0.25", "--beta", "0.25",
                "--min-pairs", "2", "--max-pairs", "6",
                "--batch-size", "2",
                "--auto-ltc", "--ltc-openings", str(self.book), "--ltc-max-pairs", "4",
            ])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = mc.cmd_submit_sprt(submit_args)
            self.assertEqual(rc, 0)
            created = json.loads(buf.getvalue())
            jid = created["job_id"]
            self.assertEqual(created.get("cand_nnue_sha256"), cand_sha)
            # Both weights are now hosted on Coordinator!
            hosted_shas = {x["sha256"] for x in store2.list_weight_artifacts()}
            self.assertEqual(hosted_shas, {base_sha, cand_sha})

            # Pre-upgrade worker (missing 'cand_nnue' capability) MUST NOT claim even if it has both weights!
            legacy_claim = store2.claim_tasks(
                worker_id="w-legacy",
                max_tasks=2,
                max_threads=4,
                worker_platform="Linux/x86_64",
                has_nnue=True,
                nnue_sha256=base_sha,
                nnue_sha256s=[base_sha, cand_sha],
                local_bin_digests={},
                worker_capabilities=[c for c in mc.WORKER_CAPABILITIES if c != "cand_nnue"],
            )
            self.assertIsNone(legacy_claim["job"])
            self.assertEqual(legacy_claim["tasks"], [])

            # Capable worker missing cand_sha MUST NOT claim!
            partial_claim = store2.claim_tasks(
                worker_id="w-missing-cand",
                max_tasks=2,
                max_threads=4,
                worker_platform="Linux/x86_64",
                has_nnue=True,
                nnue_sha256=base_sha,
                nnue_sha256s=[base_sha],
                local_bin_digests={},
                worker_capabilities=list(mc.WORKER_CAPABILITIES),
            )
            self.assertIsNone(partial_claim["job"])

            # Capable worker with --sync-weights pulls both weights, passes distinct NNUEFile per side,
            # completes SPRT -> H1_ACCEPTED -> auto-spawns LTC inheriting BOTH nnue_sha256 & cand_nnue_sha256!
            dummy_bin = self.tmp_path / "dummy_engine.exe"
            dummy_bin.write_bytes(b"dummy-engine")
            dummy_sha = mt.sha256_file(dummy_bin).lower()
            seen_opts: list[tuple[dict[str, Any], dict[str, Any]]] = []

            def fake_play_pair(**kwargs: Any) -> dict[str, Any]:
                seen_opts.append((dict(kwargs["base_opts"]), dict(kwargs["cand_opts"])))
                op = kwargs["opening"]
                op_mvs = list(op["moves"])
                # Legal 5-in-a-row win for Black (row 0 vs row 14, 9 plies after 2-ply opening -> 11 plies).
                win_tail = ["0,0", "0,14", "1,0", "1,14", "2,0", "2,14", "3,0", "3,14", "4,0"]
                win_seq = op_mvs + win_tail
                g_black_win = {
                    "winner": "black",
                    "end": "five",
                    "forfeit": None,
                    "plies": len(win_seq),
                    "opening_plies": len(op_mvs),
                    "moves": win_seq,
                    "search": [{"depth": 10, "nodes": 5000, "ms": 20.0}],
                }
                # Legal 5-in-a-row win for White (row 14 vs row 0, 10 plies after 2-ply opening -> 12 plies).
                # Use 0,5 (row 0, col 5) for Black's 5th move so it never overlaps any 1..13 opening coordinate!
                wwin_tail = ["0,0", "0,14", "1,0", "1,14", "2,0", "2,14", "3,0", "3,14", "0,5", "4,14"]
                wwin_seq = op_mvs + wwin_tail
                g_white_win = {
                    "winner": "white",
                    "end": "five",
                    "forfeit": None,
                    "plies": len(wwin_seq),
                    "opening_plies": len(op_mvs),
                    "moves": wwin_seq,
                    "search": [{"depth": 10, "nodes": 5000, "ms": 20.0}],
                }
                g_draw = {
                    "winner": None,
                    "end": "draw_adjudicated",
                    "forfeit": None,
                    "plies": len(op_mvs) + 4,
                    "opening_plies": len(op_mvs),
                    "moves": op_mvs + ["0,0", "0,14", "1,0", "1,14"],
                    "search": [{"depth": 10, "nodes": 5000, "ms": 20.0}],
                }
                is_wd = int(kwargs["pair_idx"]) == 0
                g1 = g_black_win
                g2 = g_draw if is_wd else g_white_win
                p1 = mt.cand_points(g1, "black")
                p2 = mt.cand_points(g2, "white")
                return {
                    "pair_idx": kwargs["pair_idx"],
                    "opening_id": op["id"],
                    "opening_moves": op_mvs,
                    "game_cand_black": g1,
                    "game_cand_white": g2,
                    "cand_wins": int(p1 == 2) + int(p2 == 2),
                    "draws": int(p1 == 1) + int(p2 == 1),
                    "cand_losses": int(p1 == 0) + int(p2 == 0),
                    "pair_bin": p1 + p2,
                }

            w_args = mc.build_parser().parse_args([
                "worker", "--server", url2, "--token", self.token,
                "--name", "cand-nnue-worker", "--worker-id", "w-cand-nnue",
                "--work-dir", str(self.tmp_path / "w_cand_work"),
                "--nnue", "<internal>", "--sync-weights",
                "--max-threads", "1", "--slots", "1", "--poll", "0.02",
                "--idle-exit-seconds", "0.2",
            ])
            worker = mc.ClusterWorker(w_args)
            worker.engine_mgr.resolve = lambda ref, commit, label, **kw: (dummy_bin, dummy_sha, f"git:{commit}")  # type: ignore[assignment]
            worker._probe_worker_nps = lambda *a, **kw: 250_000  # type: ignore[assignment]

            # Stop after the parent job finishes (cancel follow-up on first spawn or limit max_loops=3).
            worker._max_loops = 3
            with patch.object(mt, "play_opening_pair", side_effect=fake_play_pair):
                worker.run()

            self.assertGreaterEqual(len(seen_opts), 2)
            for b_opts, c_opts in seen_opts:
                self.assertIn("NNUEFile", b_opts)
                self.assertIn("NNUEFile", c_opts)
                self.assertNotEqual(b_opts["NNUEFile"], c_opts["NNUEFile"])
                self.assertEqual(mt.sha256_file(Path(str(b_opts["NNUEFile"]))).lower(), base_sha)
                self.assertEqual(mt.sha256_file(Path(str(c_opts["NNUEFile"]))).lower(), cand_sha)

            det = store2.get_job_detail(jid)
            self.assertEqual(det["status"], "H1_ACCEPTED")
            spawned = det.get("spawned_job_id")
            self.assertTrue(spawned)
            child_det = store2.get_job_detail(spawned)
            self.assertEqual(child_det["config"]["nnue_sha256"], base_sha)
            self.assertEqual(child_det["config"]["cand_nnue_sha256"], cand_sha)

            # Verify post-play tamper detection on staged_cand_nnue_path!
            worker._stop_event.clear()
            def tamper_cand_play(**kwargs: Any) -> dict[str, Any]:
                Path(str(kwargs["cand_opts"]["NNUEFile"])).write_bytes(b"CORRUPTED_CAND_WEIGHT")
                return fake_play_pair(**kwargs)

            tamper_task = {
                "task_idx": 0, "lease_epoch": 1, "pair_idx": 0, "matchup_id": 0,
                "opening_id": "op0", "opening_moves": ["7,7"],
            }
            staged_base = worker.nnue_by_sha[base_sha]
            staged_cand = self.tmp_path / "tamper_cand.bin.lz4"
            staged_cand.write_bytes(cand_w.read_bytes())
            tamper_job = {
                "job_id": "sprt-tamper-test",
                "config": {"mode": "movetime", "movetime": 50, "rule": "freestyle"},
            }
            with patch.object(mt, "play_opening_pair", side_effect=tamper_cand_play):
                res_t = worker._play_one_task(
                    tamper_job, tamper_task,
                    dummy_bin, dummy_sha, f"git:{COMMIT_A}", "nnue", base_sha,
                    dummy_bin, dummy_sha, f"git:{COMMIT_A}", "nnue", cand_sha,
                    {"Threads": 1, "Hash": 32, "NNUEFile": str(staged_base)},
                    {"Threads": 1, "Hash": 32, "NNUEFile": str(staged_cand)},
                    None, 1.0, 0, None,
                    staged_base, None, None, None, None, None, None,
                    staged_cand, None, None,
                )
            self.assertIsNotNone(res_t)
            self.assertIn("staged candidate NNUE weight mutated", str(res_t.get("fault") or ""))
        finally:
            srv2.shutdown()
            srv2.server_close()
            store2.close()

    def test_cand_nnue_dual_renju_batch_and_older_coordinator_failfast(self) -> None:
        w_dir = self.tmp_path / "renju_weights"
        w_dir.mkdir()
        store2 = mc.ClusterStore(self.tmp_path / "renju_cand.db", weights_dirs=[w_dir])
        srv2 = mc.ClusterHTTPServer(("127.0.0.1", 0), store2, self.token)
        port2 = srv2.server_address[1]
        url2 = f"http://127.0.0.1:{port2}"
        t2 = threading.Thread(target=srv2.serve_forever, daemon=True)
        t2.start()
        try:
            bb = self.tmp_path / "renju_base_b.bin.lz4"
            bw = self.tmp_path / "renju_base_w.bin.lz4"
            cb = self.tmp_path / "renju_cand_b.bin.lz4"
            cw = self.tmp_path / "renju_cand_w.bin.lz4"
            for p, tag in ((bb, b"BB"), (bw, b"BW"), (cb, b"CB"), (cw, b"CW")):
                p.write_bytes(tag * 256)

            manifest = {
                "jobs": [
                    {
                        "kind": "sprt",
                        "name": "renju-dual-cand-nnue",
                        "rule": "renju",
                        "base_ref": COMMIT_A,
                        "cand_ref": COMMIT_A,
                        "nnue_black": str(bb),
                        "nnue_white": str(bw),
                        "cand_nnue_black": str(cb),
                        "cand_nnue_white": str(cw),
                        "mode": "movetime",
                        "openings": str(self.book),
                        "max_pairs": 2,
                    }
                ]
            }
            mpath = self.tmp_path / "batch_renju.json"
            mpath.write_text(json.dumps(manifest), encoding="utf-8")

            b_args = mc.build_parser().parse_args([
                "submit-batch", "--server", url2, "--token", self.token,
                "--manifest", str(mpath), "--upload-weights",
            ])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = mc.cmd_submit_batch(b_args)
            self.assertEqual(rc, 0)
            out = json.loads(buf.getvalue())
            self.assertEqual(out["submitted"], 1)
            j0 = out["jobs"][0]
            self.assertEqual(j0["cand_nnue_black_sha256"], mt.sha256_file(cb).lower())
            self.assertEqual(j0["cand_nnue_white_sha256"], mt.sha256_file(cw).lower())
            self.assertEqual(len(store2.list_weight_artifacts()), 4)

            # P2-03: submit-batch --upload-weights must also upload base weight resolved via MOMOKU_NNUE_WEIGHT!
            env_base = self.tmp_path / "env_official.bin.lz4"
            env_cand = self.tmp_path / "env_cand.bin.lz4"
            env_base.write_bytes(b"ENV_BASE_" * 200)
            env_cand.write_bytes(b"ENV_CAND_" * 200)
            mpath_env = self.tmp_path / "batch_env_base.json"
            mpath_env.write_text(json.dumps({
                "jobs": [{
                    "kind": "sprt",
                    "name": "env-base-cand-batch",
                    "base_ref": COMMIT_A,
                    "cand_ref": COMMIT_A,
                    "cand_nnue": str(env_cand),
                    "mode": "movetime",
                    "openings": str(self.book),
                    "max_pairs": 2,
                }]
            }), encoding="utf-8")
            with patch.dict(os.environ, {"MOMOKU_NNUE_WEIGHT": str(env_base)}):
                b_env_args = mc.build_parser().parse_args([
                    "submit-batch", "--server", url2, "--token", self.token,
                    "--manifest", str(mpath_env), "--upload-weights",
                ])
                buf_env = io.StringIO()
                with contextlib.redirect_stdout(buf_env):
                    self.assertEqual(mc.cmd_submit_batch(b_env_args), 0)
            hosted_after_env = {x["sha256"] for x in store2.list_weight_artifacts()}
            self.assertIn(mt.sha256_file(env_base).lower(), hosted_after_env)
            self.assertIn(mt.sha256_file(env_cand).lower(), hosted_after_env)

            # P3-03: Older coordinator without 'cand_nnue' capability must fail fast on GET /api/health
            # BEFORE any POST /api/jobs is ever sent!
            old_health = {
                "ok": True,
                "protocol_version": mc.COORDINATOR_PROTOCOL_VERSION,
                "capabilities": [c for c in mc.COORDINATOR_CAPABILITIES if c != "cand_nnue"],
            }
            seen_http_calls: list[tuple[str, str]] = []

            def strict_old_http(srv: str, path: str, method: str = "GET", *a: Any, **kw: Any) -> dict[str, Any]:
                seen_http_calls.append((method, path))
                if method != "GET" or path != "/api/health":
                    raise AssertionError(f"unexpected HTTP call before capability check: {method} {path}")
                return old_health

            with patch.object(mc, "http_json", side_effect=strict_old_http):
                old_args = mc.build_parser().parse_args([
                    "submit-sprt", "--server", url2, "--token", self.token,
                    "--base-ref", COMMIT_A, "--cand-ref", COMMIT_A,
                    "--nnue", str(bb), "--cand-nnue", str(cb),
                    "--mode", "movetime", "--openings", str(self.book), "--max-pairs", "2",
                ])
                with self.assertRaises(RuntimeError) as ctx_old:
                    mc.cmd_submit_sprt(old_args)
                self.assertIn("cand_nnue", str(ctx_old.exception))
            self.assertEqual(seen_http_calls, [("GET", "/api/health")])
        finally:
            srv2.shutdown()
            srv2.server_close()
            store2.close()


if __name__ == "__main__":
    unittest.main()
