# SPDX-License-Identifier: GPL-3.0-only
#
# Copyright (C) 2024-2026 Momoku contributors
#
# This file is part of Momoku.
"""Unit tests for Momoku's Stockfish-style Pentanomial SPRT, win checker, and frozen opening books."""

from __future__ import annotations

import argparse
import io
import json
import math
import os
import re
import sys
import tempfile
import unittest
from collections import Counter
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import Mock, patch

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import momoku_tune as mt  # noqa: E402
from openings import build_books as bb  # noqa: E402
from openings import build_uho_books as bub  # noqa: E402


def d4_canonical(moves: list[tuple[int, int]], n: int = 15):
    def transforms(x: int, y: int):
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
    return best


class TestMomokuTune(unittest.TestCase):
    def test_verify_nnue_requires_local_weights(self):
        with patch.object(mt, "find_default_nnue", return_value=None), patch.object(mt, "find_cmake") as find_cmake:
            for extra in ([], ["--nnue", str(Path(__file__) / "missing.lz4")]):
                with self.subTest(extra=extra):
                    args = mt.build_parser().parse_args(["verify", "--preset", "linux-nnue-avx2", *extra])
                    self.assertNotEqual(mt.cmd_verify(args), 0)
            find_cmake.assert_not_called()

    def test_default_preset_by_platform(self):
        cases = [
            ("Windows", "AMD64", True, "nnue-avx2"),
            ("Windows", "AMD64", False, "release"),
            ("Linux", "x86_64", True, "linux-nnue-avx2"),
            ("Linux", "x86_64", False, "linux-release"),
            ("Linux", "aarch64", True, "linux-nnue-neon"),
            ("Linux", "aarch64", False, "linux-native"),
            ("Darwin", "arm64", True, "linux-nnue-neon"),
            ("Darwin", "arm64", False, "linux-native"),
        ]
        for system_name, machine_name, has_nnue, expected in cases:
            with self.subTest(system=system_name, machine=machine_name, has_nnue=has_nnue):
                with (
                    patch.object(mt.platform, "system", return_value=system_name),
                    patch.object(mt.platform, "machine", return_value=machine_name),
                ):
                    self.assertEqual(mt.default_preset(has_nnue), expected)

    def test_freestyle_win_detection(self):
        # 5 in a row horizontal for Black
        moves = [(3, 7), (0, 0), (4, 7), (0, 1), (5, 7), (0, 2), (6, 7), (0, 3), (7, 7)]
        self.assertTrue(mt.is_freestyle_win(moves))
        # Overline (6 in a row) is also a win in freestyle
        overline = [(2, 7), (0, 0), (3, 7), (0, 1), (4, 7), (0, 2), (6, 7), (0, 3), (7, 7), (0, 4), (5, 7)]
        self.assertTrue(mt.is_freestyle_win(overline))
        # 4 in a row is not a win
        self.assertFalse(mt.is_freestyle_win(moves[:-1]))

    def test_pentanomial_sprt_clear_gain(self):
        # Strong positive pair score over 128 pairs: accepts [0, +20]
        stats = mt.compute_pentanomial_sprt(
            pentanomial=[12, 4, 60, 8, 44],
            wins=156,
            draws=12,
            losses=88,
            elo0=0.0,
            elo1=20.0,
        )
        self.assertGreater(stats.elo, 50.0)
        self.assertGreater(stats.llr, stats.upper_bound)
        self.assertEqual(stats.status, "H1_ACCEPTED")
        self.assertGreater(stats.los, 0.99)

    def test_pentanomial_sprt_clear_regression(self):
        stats = mt.compute_pentanomial_sprt(
            pentanomial=[44, 8, 60, 4, 12],
            wins=88,
            draws=12,
            losses=156,
            elo0=0.0,
            elo1=20.0,
        )
        self.assertLess(stats.elo, -50.0)
        self.assertLess(stats.llr, stats.lower_bound)
        self.assertEqual(stats.status, "H0_REJECTED")
        self.assertLess(stats.los, 0.01)

    def test_pentanomial_sprt_equal_simplification(self):
        # Perfectly equal engines with realistic low pair variance over 256 pairs accept non-regression [-15, +2]
        stats = mt.compute_pentanomial_sprt(
            pentanomial=[6, 0, 244, 0, 6],
            wins=256,
            draws=0,
            losses=256,
            elo0=-15.0,
            elo1=2.0,
        )
        self.assertAlmostEqual(stats.elo, 0.0, places=5)
        self.assertGreater(stats.llr, stats.upper_bound)
        self.assertEqual(stats.status, "H1_ACCEPTED")
        self.assertTrue(math.isfinite(stats.nelo))

    def test_default_gate_presets_contract(self):
        stc = mt.PRESETS["stc"]
        ltc = mt.PRESETS["ltc"]
        vltc = mt.PRESETS["vltc"]
        simplify = mt.PRESETS["simplify"]
        self.assertEqual((stc["tc"], stc["elo0"], stc["elo1"], stc["max_pairs"]), ("20+0.2", 0.0, 4.0, 20000))
        self.assertEqual((ltc["tc"], ltc["elo0"], ltc["elo1"], ltc["max_pairs"]), ("60+0.6", 0.0, 4.0, 16000))
        self.assertEqual((vltc["tc"], vltc["elo0"], vltc["elo1"], vltc["max_pairs"]), ("180+1.8", 0.0, 4.0, 12000))
        self.assertEqual((simplify["tc"], simplify["elo0"], simplify["elo1"], simplify["max_pairs"]), ("60+0.6", -4.0, 2.0, 16000))
        self.assertEqual(mt.REFERENCE_NPS, {"nnue": 450_000, "classical": 1_280_000})
        for rule in ("freestyle", "standard", "renju"):
            self.assertEqual(
                mt.default_openings_for_rule("vltc", rule),
                mt.default_openings_for_rule("ltc", rule),
            )

    def test_frozen_opening_books_valid_and_d4_disjoint(self):
        book_specs = [
            ("freestyle_stc", "stc", mt.DEFAULT_STC_OPENINGS, "freestyle", 2048),
            ("freestyle_ltc", "ltc", mt.DEFAULT_LTC_OPENINGS, "freestyle", 1024),
            ("standard_stc", "stc", mt.DEFAULT_STANDARD_STC_OPENINGS, "standard", 2048),
            ("standard_ltc", "ltc", mt.DEFAULT_STANDARD_LTC_OPENINGS, "standard", 1024),
            ("renju_stc", "stc", mt.DEFAULT_RENJU_STC_OPENINGS, "renju", 2048),
            ("renju_ltc", "ltc", mt.DEFAULT_RENJU_LTC_OPENINGS, "renju", 1024),
        ]

        sha256_re = re.compile(r"^[0-9a-f]{64}$")

        def extract_keys(book, rule: str):
            keys = set()
            ids = set()
            for item in book["openings"]:
                self.assertNotIn(item["id"], ids)
                ids.add(item["id"])
                self.assertIsInstance(item.get("source"), str)
                self.assertTrue(item["source"].strip(), f"Missing opening source: {item['id']}")
                coords = [tuple(map(int, m.split(","))) for m in item["moves"]]
                self.assertGreaterEqual(len(coords), 1)
                self.assertEqual(len(coords), len(set(coords)))
                for x, y in coords:
                    self.assertTrue(0 <= x < 15 and 0 <= y < 15)
                self.assertTrue(bb.valid(coords, rule=rule), f"Invalid/terminal {rule} opening: {item['id']}")
                ev = item["rapfi_eval"]
                self.assertEqual(len(ev), 2)
                self.assertTrue(type(ev[0]) is int and type(ev[1]) is int, f"Non-int eval: {item['id']}")
                self.assertLessEqual(abs(ev[0]), 60)
                self.assertLessEqual(abs(ev[1]), 60)
                self.assertLessEqual(abs(ev[0] - ev[1]), 45)
                key = d4_canonical(coords)
                self.assertNotIn(key, keys, f"Duplicate D4 opening in book: {item['id']}")
                keys.add(key)
            return keys

        keys_by_book: dict[str, set] = {}
        for label, preset_name, path, rule, expected_count in book_specs:
            self.assertTrue(path.is_file(), f"Missing frozen opening book: {path}")
            self.assertEqual(mt.default_openings_for_rule(preset_name, rule), path, label)
            book = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(book.get("schema"), "momoku-opening-book-v2", label)
            self.assertEqual(book.get("board_size"), 15, label)
            self.assertEqual(book.get("coordinate_system"), "gomocup-zero-based", label)
            self.assertEqual(book.get("rule"), rule, label)
            self.assertEqual(book["count"], expected_count, label)
            self.assertEqual(book["count"], len(book["openings"]), label)
            self.assertEqual(
                dict(Counter(item["category"] for item in book["openings"])),
                book.get("composition"),
                label,
            )
            ver = book.get("verification", {})
            self.assertEqual(ver.get("nodes"), [1_000_000, 4_000_000], label)
            self.assertEqual(ver.get("window"), 60, label)
            self.assertEqual(ver.get("drift"), 45, label)
            self.assertEqual(ver.get("rapfi_eval_perspective"), "black", label)
            if rule != "freestyle":
                self.assertEqual(ver.get("rule"), rule, label)
                verifier = ver.get("verifier") or {}
                self.assertRegex(str(verifier.get("executable_sha256", "")), sha256_re, label)
                self.assertRegex(str(verifier.get("config_sha256", "")), sha256_re, label)
                models = verifier.get("model_sha256")
                self.assertIsInstance(models, list, label)
                self.assertGreater(len(models), 0, label)
                for mhash in models:
                    self.assertIsInstance(mhash, str, label)
                    self.assertRegex(mhash, sha256_re, label)
            loaded = mt.load_match_openings(path, None, rule=rule, require_explicit_non_freestyle=True)
            self.assertEqual(len(loaded), expected_count, label)
            keys_by_book[label] = extract_keys(book, rule)

        labels = [label for label, _, _, _, _ in book_specs]
        for i in range(len(labels)):
            for j in range(i + 1, len(labels)):
                a, b = labels[i], labels[j]
                overlap = keys_by_book[a] & keys_by_book[b]
                self.assertTrue(
                    not overlap,
                    f"Frozen books {a} and {b} overlap on {len(overlap)} D4-equivalent openings!",
                )

    def test_build_books_reuses_evals_only_on_matching_verification_budget(self):
        verifier = {"executable_sha256": "a", "config_sha256": "b", "model_sha256": ["c"]}
        nodes = [1_000_000, 4_000_000]
        matching = {"verifier": verifier, "nodes": nodes}
        self.assertTrue(bb.verification_matches(matching, verifier, nodes))
        self.assertFalse(bb.verification_matches(matching, verifier, [2_000_000, 8_000_000]))
        self.assertFalse(bb.verification_matches({"engine": "Rapfi Mix9SVQ (mix9svqfreestyle_bsmix), 1 thread", "nodes": nodes}, verifier, nodes))
        self.assertFalse(bb.verification_matches({"verifier": None, "nodes": nodes}, None, nodes))

    @unittest.skipIf(bb.tomllib is None, "TOML parser unavailable")
    def test_build_books_invalidates_book_and_work_scores(self):
        with tempfile.TemporaryDirectory() as dirname, ExitStack() as patches:
            root = Path(dirname)
            books, work, run = root / "bench/openings", root / "cache", root / "run"
            books.mkdir(parents=True)
            work.mkdir()
            run.mkdir()
            exe = root / "rapfi"
            exe.write_bytes(b"engine A")
            config = run / "config.toml"
            config.write_text('[[model.evaluator.weights]]\nweight_file = "net"\n', encoding="utf-8")
            weight = run / "net"
            weight.write_bytes(b"weight A")
            for name in ("dadian_f8_d10.json", "opengen_0.json"):
                (work / name).write_text("[]", encoding="utf-8")
            item = {"moves": [(7, 7)], "category": "gomocup", "source": "fixture"}
            patches.enter_context(patch.object(bb, "REPO", root))
            patches.enter_context(patch.object(bb, "gomocup_candidates", return_value=[item]))
            patches.enter_context(patch.object(bb, "json_candidates", return_value=[]))
            patches.enter_context(patch.object(bb, "swap1_scan_candidates", return_value=[]))
            patches.enter_context(patch("builtins.print"))
            pool = patches.enter_context(patch.object(bb, "RapfiPool"))
            engine = Mock()
            pool.return_value.run.side_effect = lambda fn, items, label: [fn(engine, c) for c in items]
            argv = ["build_books.py", "--rapfi", str(exe), "--rapfi-dir", str(run), "--work", str(work),
                    "--opengen", "0", "--stc", "1", "--ltc", "0"]
            patches.enter_context(patch.object(sys, "argv", argv))
            book = books / "stc_tune_256.json"
            cache = work / "verified_1000000_4000000.json"

            def build(score, calls):
                engine.search.reset_mock()
                engine.search.return_value = (score, (7, 7))
                self.assertEqual(bb.main(), 0)
                self.assertEqual(engine.search.call_count, calls)
                return json.loads(book.read_text(encoding="utf-8"))["openings"][0]["rapfi_eval"]

            self.assertEqual(build(11, 2), [11, 11])
            self.assertEqual(build(99, 0), [11, 11])
            weight.write_bytes(b"weight B")  # Both caches contain A.
            self.assertEqual(build(22, 2), [22, 22])
            cache.unlink()  # Exercise the preserved-book path alone.
            config.write_text(config.read_text(encoding="utf-8") + "\n# config B\n", encoding="utf-8")
            self.assertEqual(build(33, 2), [33, 33])
            book.unlink()  # Exercise the work cache alone.
            exe.write_bytes(b"engine B")
            self.assertEqual(build(44, 2), [44, 44])
            book.unlink()
            cache.write_text(json.dumps(json.loads(cache.read_text(encoding="utf-8"))["results"]), encoding="utf-8")
            self.assertEqual(build(55, 2), [55, 55])

    @unittest.skipIf(bb.tomllib is None, "TOML parser unavailable")
    def test_verifier_hashes_referenced_models_in_rapfi_lookup_order(self):
        with tempfile.TemporaryDirectory() as dirname:
            root = Path(dirname)
            run = root / "run"
            run.mkdir()
            exe = root / "rapfi"
            exe.write_bytes(b"rapfi")
            config = '[model]\nbinary_file="classic"\n[[model.evaluator.weights]]\n'
            config += 'weight_file_black="black"\nweight_file_white="white"\n'
            (run / "config.toml").write_text(config, encoding="utf-8")
            models = [root / "black", root / "white", run / "classic"]
            for path in models:
                path.write_bytes(b"v1")
            for path in models:
                before = bb.verifier_identity(exe, run)
                path.write_bytes(b"v2")
                self.assertNotEqual(bb.verifier_identity(exe, run), before, path.name)
            (run / "black").write_bytes(b"override")
            before = bb.verifier_identity(exe, run)
            (root / "black").write_bytes(b"unused")
            self.assertEqual(bb.verifier_identity(exe, run), before)
            (run / "black").unlink()
            self.assertNotEqual(bb.verifier_identity(exe, run), before)

    def test_review_verdict_logic(self):
        v, _ = mt.evaluate_review_verdict(["VERSION modified"], None, None)
        self.assertEqual(v, "BLOCKED_GUARDRAIL")

        v, _ = mt.evaluate_review_verdict([], {"non_functional_identical": True, "median_delta_pct": 2.4}, None)
        self.assertEqual(v, "APPROVE_NFC_PERF")

        v, _ = mt.evaluate_review_verdict([], {"non_functional_identical": True, "median_delta_pct": -2.1}, None)
        self.assertEqual(v, "REJECT_NFC_SLOWDOWN")

        v, _ = mt.evaluate_review_verdict(
            [],
            {"non_functional_identical": False, "median_delta_pct": -0.3},
            {"audit": {"status": "PASS"}, "sprt": {"status": "H1_ACCEPTED", "elo": 24.5, "llr": 3.01}},
        )
        self.assertEqual(v, "APPROVE_SPRT_PASS")

        v, _ = mt.evaluate_review_verdict(
            [],
            {"non_functional_identical": False, "median_delta_pct": 0.1},
            {"audit": {"status": "PASS"}, "sprt": {"status": "H0_REJECTED", "elo": -12.0, "llr": -3.05}},
        )
        self.assertEqual(v, "REJECT_SPRT_FAIL")

        v, _ = mt.evaluate_review_verdict(
            [],
            {"non_functional_identical": False, "median_delta_pct": 0.1},
            {"sprt": {"status": "H1_ACCEPTED", "elo": 30.0, "llr": 3.0}, "audit": {"status": "FAIL", "summary": "x"}},
        )
        self.assertEqual(v, "BLOCKED_AUDIT_FAIL")

    def test_parse_search_info_takes_final_iteration(self):
        lines = [
            "info depth 6 seldepth 5 score cp -76 nodes 416 nps 208000 time 2 pv 4,7 9,7",
            "info depth 7 seldepth 5 score cp -116 upperbound nodes 788 nps 262666 time 3 pv 4,7 7,8",
            "info depth 9 seldepth 7 score cp -147 nodes 2000 nps 285714 time 7 pv 8,7 8,6 9,5",
            "info nodes 2000",
            "bestmove 8,7",
        ]
        info = mt.parse_search_info(lines)
        self.assertEqual((info["depth"], info["seldepth"], info["score"], info["nodes"]), (9, 7, -147, 2000))
        self.assertIsNone(info["bound"])
        self.assertEqual(info["pv"], ["8,7", "8,6", "9,5"])

    def test_multipv_draw_score_belongs_to_bestmove(self):
        lines = [
            "info depth 6 score cp 94 lowerbound nodes 80 pv 10,4 7,8",
            "info depth 6 score cp 49 nodes 90 pv 8,5",
            "info depth 6 score cp 6 nodes 95 pv 8,4",
            "info nodes 100",
        ]
        played = mt.parse_search_info(lines + ["bestmove 10,4"])
        self.assertEqual((played["score"], played["bound"], played["pv"], played["nodes"]),
                         (94, "l", ["10,4", "7,8"], 100))
        unknown = mt.parse_search_info(lines + ["bestmove 7,7"])
        self.assertEqual((unknown["score"], unknown["pv"], unknown["nodes"]), (None, [], 100))

    def test_parse_tc_and_budget_label(self):
        self.assertEqual(mt.parse_tc("10+0.1"), (10000.0, 100.0))
        self.assertEqual(mt.parse_tc("60+0.6"), (60000.0, 600.0))
        self.assertEqual(mt.parse_tc("5"), (5000.0, 0.0))
        with self.assertRaises(ValueError):
            mt.parse_tc("10/40")
        label = mt.budget_label({"mode": "clock", "tc": "10+0.1", "tc_ms": [10710.0, 107.1], "tc_scale": 1.071})
        self.assertIn("10+0.1", label)
        self.assertIn("1.071", label)

    def test_rejudge_time_forfeit(self):
        opening = ["7,7", "8,8"]
        moves = opening + ["0,0", "14,14", "1,0"]  # white to move, then flags
        game = {"winner": "black", "end": "time_forfeit", "forfeit": {"side": "white", "ms": 120.0, "clock_before": 80.0}, "moves": moves}
        self.assertEqual(mt.rejudge_game(game, opening), ("black", []))
        wrong_side = dict(game, forfeit={"side": "black", "ms": 120.0, "clock_before": 80.0})
        _, problems = mt.rejudge_game(wrong_side, opening)
        self.assertTrue(any("was to move" in p for p in problems))

    def test_clock_audit_replays_clocks_and_flags_forfeits(self):
        import dataclasses
        import tempfile

        book = json.loads(mt.DEFAULT_STC_OPENINGS.read_text(encoding="utf-8"))["openings"]
        seed = 11
        schedule = list(book)
        mt.random.Random(seed).shuffle(schedule)
        base_ms, inc_ms = 1000.0, 10.0

        def clock_game(opening: list[str], spend_ms: float, forfeit_at: int | None) -> dict:
            used = set(opening)
            ya, yb = [y for y in (0, 14, 1, 13) if not any(f"{x},{y}" in used for x in range(15))][:2]
            moves, search = list(opening), []
            clk = {"black": base_ms, "white": base_ms}
            for k in range(9):
                side = "black" if len(moves) % 2 == 0 else "white"
                if forfeit_at == k:
                    ff = {"side": side, "ms": clk[side] + 50.0, "clock_before": round(clk[side], 1)}
                    winner = "white" if side == "black" else "black"
                    return {"winner": winner, "end": "time_forfeit", "forfeit": ff, "plies": len(moves),
                            "opening_plies": len(opening), "moves": moves, "search": search}
                clk[side] = clk[side] - spend_ms + inc_ms
                search.append({"depth": 5, "seldepth": 5, "score": 0, "bound": None, "nodes": 100, "ms": spend_ms, "pv": [], "clock": round(clk[side], 1)})
                moves.append(f"{k // 2},{ya}" if k % 2 == 0 else f"{10 + k // 2},{yb}")
            first = "black" if len(opening) % 2 == 0 else "white"
            return {"winner": first, "end": "five", "forfeit": None, "plies": len(moves),
                    "opening_plies": len(opening), "moves": moves, "search": search}

        def write_match(out: Path, games: list[tuple[dict, dict]]) -> None:
            pairs, pent, w, l = [], [0] * 5, 0, 0
            for i, (ga, gb) in enumerate(games):
                pa, pb = mt.cand_points(ga, "black"), mt.cand_points(gb, "white")
                pairs.append({"pair_idx": i, "opening_id": schedule[i]["id"], "opening_moves": schedule[i]["moves"],
                              "pair_bin": pa + pb, "cand_wins": int(pa == 2) + int(pb == 2), "draws": 0,
                              "cand_losses": int(pa == 0) + int(pb == 0), "game_cand_black": ga, "game_cand_white": gb})
                pent[pa + pb] += 1
                w += pairs[-1]["cand_wins"]
                l += pairs[-1]["cand_losses"]
            (out / "games.jsonl").write_text("".join(json.dumps(p) + "\n" for p in pairs), encoding="utf-8")
            st = mt.compute_pentanomial_sprt(pent, w, 0, l, 0.0, 20.0)
            report = {"mode": "clock", "tc": "1+0.01", "tc_ms": [base_ms, inc_ms], "tc_scale": 1.0, "nodes": 0, "movetime": 0,
                      "elo0": 0.0, "elo1": 20.0, "alpha": 0.05, "beta": 0.05, "seed": seed, "min_pairs": 12,
                      "planned_pairs": len(pairs), "workers": 1, "openings": str(mt.DEFAULT_STC_OPENINGS),
                      "openings_sha256": mt.sha256_file(mt.DEFAULT_STC_OPENINGS), "base_options": {}, "cand_options": {},
                      "games_sha256": mt.sha256_file(out / "games.jsonl"),
                      "sprt": dataclasses.asdict(dataclasses.replace(st, status="INCONCLUSIVE" if st.status == "running" else st.status))}
            (out / "report.json").write_text(json.dumps(report), encoding="utf-8")

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            clean = [(clock_game(schedule[i]["moves"], 50.0, None), clock_game(schedule[i]["moves"], 50.0, None)) for i in range(2)]
            write_match(out, clean)
            audit = mt.audit_match_dir(out)
            status = {c["name"]: c["status"] for c in audit["checks"]}
            self.assertEqual(audit["status"], "PASS", audit["checks"])
            self.assertEqual((status["search_budget"], status["time_forfeits"]), ("pass", "pass"))

            # A game that overspent its clock without being forfeited is caught by the clock replay.
            overspent = clock_game(schedule[0]["moves"], 400.0, None)
            write_match(out, [(overspent, clean[0][1]), clean[1]])
            status = {c["name"]: c["status"] for c in mt.audit_match_dir(out)["checks"]}
            self.assertEqual(status["search_budget"], "fail")

            # A legitimate flag is scored as a loss and fails the zero-fault check.
            flagged = clock_game(schedule[0]["moves"], 50.0, 3)
            write_match(out, [(flagged, clean[0][1]), clean[1]])
            status = {c["name"]: c["status"] for c in mt.audit_match_dir(out)["checks"]}
            self.assertEqual((status["game_rejudge"], status["search_budget"], status["time_forfeits"]), ("pass", "pass", "fail"))

    def test_rejudge_game_detects_forged_results(self):
        opening = ["7,7", "8,8"]
        black_five = opening + ["0,0", "14,14", "1,0", "14,13", "2,0", "14,12", "3,0", "14,11", "4,0"]
        winner, problems = mt.rejudge_game({"winner": "black", "plies": len(black_five), "moves": black_five}, opening)
        self.assertEqual((winner, problems), ("black", []))

        _, problems = mt.rejudge_game({"winner": "white", "moves": black_five}, opening)
        self.assertTrue(any("re-judged winner" in p for p in problems))

        _, problems = mt.rejudge_game({"winner": "black", "moves": black_five + ["5,5"]}, opening)
        self.assertTrue(any("continued" in p for p in problems))

        _, problems = mt.rejudge_game({"winner": None, "moves": opening + ["0,0", "0,0"]}, opening)
        self.assertTrue(any("occupied" in p for p in problems))

        _, problems = mt.rejudge_game({"winner": None, "moves": opening + ["0,0"]}, opening)
        self.assertTrue(any("non-full board" in p for p in problems))

    def test_audit_and_report_roundtrip_and_tamper_detection(self):
        import dataclasses
        import tempfile

        book = json.loads(mt.DEFAULT_STC_OPENINGS.read_text(encoding="utf-8"))["openings"]
        seed, n_pairs, budget = 7, 6, 5000
        schedule = list(book)
        mt.random.Random(seed).shuffle(schedule)

        def scripted_game(opening: list[str], first_mover_wins: bool, cand_black: bool) -> dict:
            used = set(opening)
            rows = [y for y in (0, 14, 1, 13) if not any(f"{x},{y}" in used for x in range(15))][:2]
            ya, yb = rows
            # The side to move first after the opening ("A") wins with 5 in a row, or blunders a gapped line.
            a_cols = [0, 1, 2, 3, 4] if first_mover_wins else [0, 1, 2, 3, 5]
            moves = list(opening)
            for k in range(5):
                moves.append(f"{a_cols[k]},{ya}")
                if first_mover_wins and k == 4:
                    break
                moves.append(f"{10 + k},{yb}")
            first_color = "black" if len(opening) % 2 == 0 else "white"
            other = "white" if first_color == "black" else "black"
            winner = first_color if first_mover_wins else other
            n_engine = len(moves) - len(opening)
            search = [{"depth": 8, "seldepth": 9, "score": 10 * k, "bound": None, "nodes": budget - k, "ms": 3.0, "pv": []} for k in range(n_engine)]
            return {"winner": winner, "end": "five", "plies": len(moves), "opening_plies": len(opening), "moves": moves, "search": search}

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            pairs = []
            pent, w, d, l = [0] * 5, 0, 0, 0
            for i in range(n_pairs):
                op = schedule[i]
                ga = scripted_game(op["moves"], i % 2 == 0, True)
                gb = scripted_game(op["moves"], i % 3 == 0, False)
                pa, pb = mt.cand_points(ga, "black"), mt.cand_points(gb, "white")
                pairs.append(
                    {
                        "pair_idx": i, "opening_id": op["id"], "opening_moves": op["moves"], "pair_bin": pa + pb,
                        "cand_wins": int(pa == 2) + int(pb == 2), "draws": 0, "cand_losses": int(pa == 0) + int(pb == 0),
                        "game_cand_black": ga, "game_cand_white": gb, "seq": i + 1, "elapsed_s": float(i),
                    }
                )
                pent[pa + pb] += 1
                w += pairs[-1]["cand_wins"]
                l += pairs[-1]["cand_losses"]
            (out / "games.jsonl").write_text("".join(json.dumps(p) + "\n" for p in pairs), encoding="utf-8")
            st = mt.compute_pentanomial_sprt(pent, w, d, l, 0.0, 20.0)
            report = {
                "schema": "momoku-sprt-match-v2", "preset": "stc", "mode": "nodes", "nodes": budget, "movetime": 100,
                "elo0": 0.0, "elo1": 20.0, "alpha": 0.05, "beta": 0.05, "seed": seed, "min_pairs": 12,
                "planned_pairs": n_pairs, "workers": 2, "base": "/nonexistent/base", "base_sha256": "0" * 64,
                "cand": "/nonexistent/cand", "cand_sha256": "1" * 64, "nnue": None, "nnue_sha256": None,
                "openings": str(mt.DEFAULT_STC_OPENINGS), "openings_sha256": mt.sha256_file(mt.DEFAULT_STC_OPENINGS),
                "base_options": {"Threads": 1}, "cand_options": {"Threads": 1}, "git_rev": "test",
                "games_sha256": mt.sha256_file(out / "games.jsonl"),
                "sprt": dataclasses.asdict(dataclasses.replace(st, status="INCONCLUSIVE" if st.status == "running" else st.status)),
            }
            (out / "report.json").write_text(json.dumps(report), encoding="utf-8")

            audit = mt.audit_match_dir(out)
            failed = [c for c in audit["checks"] if c["status"] == "fail"]
            self.assertEqual(audit["status"], "PASS", failed)
            by_name = {c["name"]: c["status"] for c in audit["checks"]}
            for name in ("games_log_integrity", "opening_schedule", "pair_completeness", "game_rejudge", "search_budget", "sprt_recompute", "stopping_rule"):
                self.assertEqual(by_name[name], "pass", name)

            (out / "audit.json").write_text(json.dumps(audit), encoding="utf-8")
            html = mt.render_match_html(out).read_text(encoding="utf-8")
            self.assertNotIn(mt.REPORT_DATA_PLACEHOLDER, html)
            self.assertIn('"audit":{"schema":"momoku-match-audit-v1"', html)

            # Forge: claim a better Elo in the summary
            forged = dict(report, sprt=dict(report["sprt"], elo=report["sprt"]["elo"] + 25))
            (out / "report.json").write_text(json.dumps(forged), encoding="utf-8")
            self.assertEqual(mt.audit_match_dir(out)["status"], "FAIL")

            # Forge: silently drop a losing pair and re-sign the log + summary consistently
            kept = [p for p in pairs if p["pair_bin"] > 0][: n_pairs - 1]
            (out / "games.jsonl").write_text("".join(json.dumps(p) + "\n" for p in kept), encoding="utf-8")
            pent2 = [0] * 5
            for p in kept:
                pent2[p["pair_bin"]] += 1
            st2 = mt.compute_pentanomial_sprt(
                pent2, sum(p["cand_wins"] for p in kept), 0, sum(p["cand_losses"] for p in kept), 0.0, 20.0
            )
            resigned = dict(
                report,
                games_sha256=mt.sha256_file(out / "games.jsonl"),
                sprt=dataclasses.asdict(dataclasses.replace(st2, status="INCONCLUSIVE")),
            )
            (out / "report.json").write_text(json.dumps(resigned), encoding="utf-8")
            audit = mt.audit_match_dir(out)
            self.assertEqual(audit["status"], "FAIL")
            self.assertEqual({c["name"]: c["status"] for c in audit["checks"]}["pair_completeness"], "fail")

    def test_detect_game_anomalies_tactical_clock_and_false_positive_guards(self):
        # 1. Exact Botzone PR #76 scenario: Black claims +31980 then flips to -31995 next turn -> mate_flip (not phantom/blunder)
        g_flip = {
            "opening_plies": 0,
            "plies": 5,
            "winner": "white",
            "end": "five",
            "moves": ["5,6", "7,4", "7,7", "5,7", "6,3"],
            "search": [
                {"depth": 26, "score": 31980, "bound": None, "clock": 8000.0},
                {"depth": 20, "score": 500, "bound": None, "clock": 7900.0},
                {"depth": 199, "score": -31995, "bound": None, "clock": 7995.0},
                {"depth": 199, "score": 31996, "bound": None, "clock": 7800.0},
                {"depth": 199, "score": -31997, "bound": None, "clock": 7990.0},
            ],
        }
        evs_flip = mt.detect_game_anomalies(g_flip)
        self.assertEqual([e["kind"] for e in evs_flip], ["mate_flip"])
        self.assertEqual(evs_flip[0]["severity"], "high")
        self.assertEqual((evs_flip[0]["side"], evs_flip[0]["prev_cp"], evs_flip[0]["cur_cp"]), ("black", 31980, -31995))

        # 2. phantom_win: exact winning mate declared, game ends draw without flipping to -30000
        g_phantom = {
            "opening_plies": 0,
            "plies": 4,
            "winner": None,
            "end": "draw_adjudicated_score",
            "moves": ["7,7", "8,8", "7,8", "8,7"],
            "search": [
                {"depth": 18, "score": 31982, "bound": None},
                {"depth": 18, "score": 0, "bound": None},
                {"depth": 18, "score": 5, "bound": None},
                {"depth": 18, "score": 0, "bound": None},
            ],
        }
        evs_ph = mt.detect_game_anomalies(g_phantom)
        self.assertEqual([e["kind"] for e in evs_ph], ["phantom_win"])
        self.assertEqual(evs_ph[0]["severity"], "high")

        # 2b. draw_adjudicated_ply truncating a legitimate late mate (w_ply=139, +31996 -> mate at 143 > 140)
        # must NOT false-positive, while an earlier mate that should have finished by ply 140 MUST still fire.
        g_ply_cap_cutoff = {
            "opening_plies": 138,
            "plies": 140,
            "winner": None,
            "end": "draw_adjudicated_ply",
            "moves": ["0,0"] * 138 + ["2,2", "0,6"],
            "search": [
                {"depth": 1, "score": 31996, "bound": None},  # ply 139: mate-in-4 -> ply 143 > 140
                {"depth": 10, "score": -31997, "bound": None},  # ply 140: hits ply cap
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_ply_cap_cutoff), [])

        g_ply_cap_real_phantom = {
            "opening_plies": 136,
            "plies": 140,
            "winner": None,
            "end": "draw_adjudicated_ply",
            "moves": ["0,0"] * 136 + ["2,2", "0,6", "3,3", "4,4"],
            "search": [
                {"depth": 10, "score": 31998, "bound": None},  # ply 137: mate-in-2 -> ply 139 <= 140!
                {"depth": 10, "score": 0, "bound": None},
                {"depth": 10, "score": 50, "bound": None},
                {"depth": 10, "score": 0, "bound": None},
            ],
        }
        self.assertEqual([e["kind"] for e in mt.detect_game_anomalies(g_ply_cap_real_phantom)], ["phantom_win"])

        # 3. blunder_to_mate (high: effective mate <= 12 plies) vs deep_blunder_to_mate (warn: > 12 plies)
        g_blunder = {
            "opening_plies": 0,
            "plies": 4,
            "winner": "white",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8", "8,7"],
            "search": [
                {"depth": 16, "score": 862, "bound": None},
                {"depth": 16, "score": 100, "bound": None},
                {"depth": 16, "score": -31995, "bound": None},
                {"depth": 16, "score": 31996, "bound": None},
            ],
        }
        evs_bl = mt.detect_game_anomalies(g_blunder)
        self.assertEqual([e["kind"] for e in evs_bl], ["blunder_to_mate"])
        self.assertEqual((evs_bl[0]["severity"], evs_bl[0]["prev_cp"], evs_bl[0]["cur_cp"]), ("high", 862, -31995))

        g_short_mate = {
            "opening_plies": 0,
            "plies": 3,
            "winner": "white",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8"],
            "search": [
                {"depth": 16, "score": 9, "bound": None},
                {"depth": 16, "score": 0, "bound": None},
                {"depth": 16, "score": -31989, "bound": None},  # mate in 11 plies (<= 12) -> high
            ],
        }
        evs_short = mt.detect_game_anomalies(g_short_mate)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_short], [("blunder_to_mate", "high")])

        g_deep_vct_winning = dict(g_short_mate, search=[
            {"depth": 23, "score": 745, "bound": None},
            {"depth": 26, "score": 0, "bound": None},
            {"depth": 43, "score": -31977, "bound": None},  # 23-ply VCT horizon (> 12), prev_cp >= 150 -> warn
        ])
        evs_deep = mt.detect_game_anomalies(g_deep_vct_winning)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_deep], [("deep_blunder_to_mate", "warn")])

        g_mid_vct_equal = dict(g_short_mate, search=[
            {"depth": 28, "score": 15, "bound": None},
            {"depth": 28, "score": 0, "bound": None},
            {"depth": 40, "score": -31985, "bound": None},  # 15-ply mate (12 < 15 <= 16), prev_cp >= 0 -> warn
        ])
        evs_mid = mt.detect_game_anomalies(g_mid_vct_equal)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_mid], [("deep_blunder_to_mate", "warn")])

        g_long_mate = dict(g_short_mate, search=[
            {"depth": 16, "score": 20, "bound": None},
            {"depth": 16, "score": 0, "bound": None},
            {"depth": 16, "score": -31970, "bound": None},  # mate in 30 plies (> 16), prev_cp < 150 -> no false positive
        ])
        self.assertEqual(mt.detect_game_anomalies(g_long_mate), [])

        # 3b. singleForcedMove depth=1 static eval during a VCF must not overwrite the last real search baseline,
        #     and effective mate distance must add skipped plies (ply - prev_ply - 2):
        #     - Already lost (-1348 at depth 24) -> forced depth=1 (+317) -> mated (-31989) => no false positive!
        #     - Winning (+400 at ply 1) -> forced ply 3 -> mated (-31991 at ply 5: eff 9+2=11 <= 12) => high blunder_to_mate!
        #     - Winning (+400 at ply 1) -> forced ply 3 -> mated (-31989 at ply 5: eff 11+2=13 > 12) => warn deep_blunder_to_mate!
        #     - Equal (+11 at ply 1) -> forced ply 3 -> mated (-31987 at ply 5: eff 13+2=15 <= 16) => warn deep_blunder_to_mate!
        #     - Equal (+11 at ply 1) -> 2 forced plies (3,5) -> mated (-31987 at ply 7: eff 13+4=17 > 16) => no alert!
        g_vcf_already_lost = {
            "opening_plies": 0,
            "plies": 5,
            "winner": "white",
            "end": "five",
            "moves": ["7,9", "9,13", "6,13", "8,11", "1,13"],
            "search": [
                {"depth": 24, "score": -1348, "bound": None},
                {"depth": 1, "score": 31976, "bound": None},
                {"depth": 1, "score": 317, "bound": None},  # forced single move, shallow static eval
                {"depth": 10, "score": 31988, "bound": None},
                {"depth": 199, "score": -31989, "bound": None},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_vcf_already_lost), [])

        g_vcf_short_blunder = dict(g_vcf_already_lost, search=[
            {"depth": 24, "score": 400, "bound": None},  # real decision blunder at ply 1
            {"depth": 1, "score": 31976, "bound": None},
            {"depth": 1, "score": 50, "bound": None},  # forced single move, depth=1
            {"depth": 10, "score": 31990, "bound": None},
            {"depth": 199, "score": -31991, "bound": None},  # eff = 9 + (5-1-2) = 11 <= 12 -> high
        ])
        evs_vcf_short = mt.detect_game_anomalies(g_vcf_short_blunder)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_vcf_short], [("blunder_to_mate", "high")])
        self.assertEqual((evs_vcf_short[0]["prev_ply"], evs_vcf_short[0]["move"], evs_vcf_short[0]["prev_cp"]), (1, "7,9", 400))

        g_vcf_deep_blunder = dict(g_vcf_already_lost, search=[
            {"depth": 24, "score": 400, "bound": None},  # real decision blunder at ply 1
            {"depth": 1, "score": 31976, "bound": None},
            {"depth": 1, "score": 50, "bound": None},  # forced single move, depth=1
            {"depth": 10, "score": 31988, "bound": None},
            {"depth": 199, "score": -31989, "bound": None},  # eff = 11 + (5-1-2) = 13 > 12 -> warn
        ])
        evs_vcf_deep = mt.detect_game_anomalies(g_vcf_deep_blunder)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_vcf_deep], [("deep_blunder_to_mate", "warn")])
        self.assertEqual((evs_vcf_deep[0]["prev_ply"], evs_vcf_deep[0]["move"], evs_vcf_deep[0]["prev_cp"]), (1, "7,9", 400))

        g_vcf_equal_skipped = dict(g_vcf_already_lost, search=[
            {"depth": 32, "score": 11, "bound": None},
            {"depth": 30, "score": 31984, "bound": None},
            {"depth": 1, "score": None, "bound": None},  # cold-TT singleForcedMove at ply 3
            {"depth": 30, "score": 31986, "bound": None},
            {"depth": 43, "score": -31987, "bound": None},  # eff = 13 + (5-1-2) = 15 (12 < 15 <= 16) -> warn
        ])
        self.assertEqual(
            [(e["kind"], e["severity"]) for e in mt.detect_game_anomalies(g_vcf_equal_skipped)],
            [("deep_blunder_to_mate", "warn")],
        )

        g_vcf_equal_two_skipped = {
            "opening_plies": 0,
            "plies": 7,
            "winner": "white",
            "end": "five",
            "moves": ["7,9", "9,13", "6,13", "8,11", "5,12", "8,12", "1,13"],
            "search": [
                {"depth": 32, "score": 11, "bound": None},
                {"depth": 30, "score": 31982, "bound": None},
                {"depth": 1, "score": None, "bound": None},
                {"depth": 30, "score": 31984, "bound": None},
                {"depth": 1, "score": None, "bound": None},
                {"depth": 30, "score": 31986, "bound": None},
                {"depth": 43, "score": -31987, "bound": None},  # eff = 13 + (7-1-2) = 17 > 16, prev_cp=11 -> none
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_vcf_equal_two_skipped), [])

        # Warm-TT singleForcedMove (PR #83: depth >= 2, nodes == 0) must also NOT overwrite prev_entry:
        # reproduces stc-1712-opengen-7ply (ply 69 mv 10,10 -> ply 71 forced 13,9 d=18 nodes=0 -> ply 73 -M11),
        # attributing the blunder to the real choice (ply 1, 10,10) with effective distance 11+2=13 (warn).
        g_warm_tt_forced = {
            "opening_plies": 0,
            "plies": 5,
            "winner": "white",
            "end": "five",
            "moves": ["10,10", "10,9", "13,9", "12,7", "7,3"],
            "search": [
                {"depth": 21, "nodes": 21421, "score": 0, "bound": None},
                {"depth": 14, "nodes": 12834, "score": 31986, "bound": None},
                {"depth": 18, "nodes": 0, "score": 0, "bound": None},  # warm-TT forced single move
                {"depth": 12, "nodes": 4467, "score": 31988, "bound": None},
                {"depth": 116, "nodes": 78203, "score": -31989, "bound": None},
            ],
        }
        evs_warm_forced = mt.detect_game_anomalies(g_warm_tt_forced)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_warm_forced], [("deep_blunder_to_mate", "warn")])
        self.assertEqual((evs_warm_forced[0]["prev_ply"], evs_warm_forced[0]["ply"], evs_warm_forced[0]["move"]), (1, 5, "10,10"))

        # A warm-TT forced move (nodes == 0) that itself sees a short mate MUST still fire against the prior choice,
        # while a non-mate warm-TT forced move must NOT trigger a spurious eval_cliff.
        g_warm_tt_forced_mated = dict(g_warm_tt_forced, search=[
            {"depth": 21, "nodes": 20000, "score": 400, "bound": None},
            {"depth": 14, "nodes": 12000, "score": 31994, "bound": None},
            {"depth": 18, "nodes": 0, "score": -31995, "bound": None},
            {"depth": 12, "nodes": 5000, "score": 31996, "bound": None},
            {"depth": 10, "nodes": 1000, "score": -31997, "bound": None},
        ])
        evs_wfm = mt.detect_game_anomalies(g_warm_tt_forced_mated)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_wfm], [("blunder_to_mate", "high")])
        self.assertEqual((evs_wfm[0]["prev_ply"], evs_wfm[0]["ply"], evs_wfm[0]["move"]), (1, 3, "10,10"))

        g_warm_tt_forced_cliff = {
            "opening_plies": 0,
            "plies": 3,
            "winner": "white",
            "end": "five",
            "moves": ["10,10", "10,9", "13,9"],
            "search": [
                {"depth": 21, "nodes": 20000, "score": 400, "bound": None},
                {"depth": 14, "nodes": 12000, "score": 600, "bound": None},
                {"depth": 18, "nodes": 0, "score": -800, "bound": None},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_warm_tt_forced_cliff), [])

        # 3c. An earlier deep VCT warn must NOT swallow a subsequent high short-mate blunder on the same side,
        #     whereas an earlier high blunder stays high and a second warn does not overwrite the first warn.
        g_warn_then_high = {
            "opening_plies": 0,
            "plies": 7,
            "winner": "white",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8", "8,7", "6,6", "9,9", "5,5"],
            "search": [
                {"depth": 20, "score": 200, "bound": None},
                {"depth": 20, "score": 0, "bound": None},
                {"depth": 35, "score": -31977, "bound": None},  # ply 3: deep_blunder_to_mate (-M23, warn)
                {"depth": 20, "score": 0, "bound": None},
                {"depth": 20, "score": 20, "bound": None},  # ply 5: opponent lets black recover
                {"depth": 20, "score": 0, "bound": None},
                {"depth": 30, "score": -31995, "bound": None},  # ply 7: short mate (-M5, high) must supersede warn
            ],
        }
        evs_w2h = mt.detect_game_anomalies(g_warn_then_high)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_w2h], [("blunder_to_mate", "high")])
        self.assertEqual((evs_w2h[0]["prev_ply"], evs_w2h[0]["ply"], evs_w2h[0]["prev_cp"], evs_w2h[0]["cur_cp"]), (5, 7, 20, -31995))

        # 3 games of (+200 -> -M23 -> +20 -> -M5) on cand must trigger blunder_to_mate AND asymmetric_blunders.
        tr_w2h = mt.MatchAnomalyTracker(cand_label="cand", base_label="base")
        g_quiet_ok = {
            "opening_plies": 0,
            "plies": 2,
            "winner": "black",
            "end": "five",
            "moves": ["7,7", "8,8"],
            "search": [{"depth": 14, "score": 50, "bound": None}, {"depth": 14, "score": -50, "bound": None}],
        }
        for i in range(3):
            tr_w2h.add_pair(
                {
                    "pair_idx": i,
                    "opening_id": f"op-{i}",
                    "opening_moves": [],
                    "game_cand_black": g_warn_then_high,
                    "game_cand_white": g_quiet_ok,
                }
            )
        w2h_codes = {w["code"]: w for w in tr_w2h.summarize()["warnings"]}
        self.assertIn("blunder_to_mate", w2h_codes)
        self.assertEqual(w2h_codes["blunder_to_mate"]["count"], 3)
        self.assertIn("asymmetric_blunders", w2h_codes)

        g_high_then_warn = dict(g_warn_then_high, search=[
            {"depth": 20, "score": 200, "bound": None},
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 30, "score": -31995, "bound": None},  # ply 3: high
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 20, "score": 300, "bound": None},
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 35, "score": -31977, "bound": None},  # ply 7: warn must NOT overwrite earlier high
        ])
        evs_h2w = mt.detect_game_anomalies(g_high_then_warn)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_h2w], [("blunder_to_mate", "high")])
        self.assertEqual((evs_h2w[0]["prev_ply"], evs_h2w[0]["ply"]), (1, 3))

        g_warn_then_warn = dict(g_warn_then_high, search=[
            {"depth": 20, "score": 200, "bound": None},
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 35, "score": -31977, "bound": None},  # ply 3: first warn
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 20, "score": 300, "bound": None},
            {"depth": 20, "score": 0, "bound": None},
            {"depth": 35, "score": -31979, "bound": None},  # ply 7: second warn keeps first warn
        ])
        evs_w2w = mt.detect_game_anomalies(g_warn_then_warn)
        self.assertEqual([(e["kind"], e["severity"]) for e in evs_w2w], [("deep_blunder_to_mate", "warn")])
        self.assertEqual((evs_w2w[0]["prev_ply"], evs_w2w[0]["ply"]), (1, 3))

        # 4. eval_cliff + low_clock
        g_cliff = {
            "opening_plies": 0,
            "plies": 4,
            "winner": "white",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8", "8,7"],
            "search": [
                {"depth": 14, "score": 350, "bound": None, "clock": 1500.0},
                {"depth": 14, "score": -200, "bound": None, "clock": 120.5},
                {"depth": 14, "score": -850, "bound": None, "clock": 1400.0},
                {"depth": 14, "score": 900, "bound": None, "clock": 180.0},
            ],
        }
        evs_cl = mt.detect_game_anomalies(g_cliff)
        self.assertEqual([e["kind"] for e in evs_cl], ["eval_cliff", "low_clock"])
        self.assertEqual(evs_cl[0]["swing_cp"], -1200)
        self.assertEqual(evs_cl[1]["clock_ms"], 120.5)

        # 4b. TC-scaled low_clock threshold eliminates STC false positives AND catches LTC near-forfeits
        #     (200 ms cap applies to pre-increment remaining time, not post-increment clock).
        self.assertAlmostEqual(mt.low_clock_threshold_ms((4610.0, 46.1)), 66.1, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((10000.0, 100.0)), 120.0, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((27660.0, 276.6)), 331.92, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((60000.0, 600.0)), 720.0, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((300000.0, 3000.0)), 3200.0, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((10000.0, 0.0)), 50.0, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms((60000.0, 0.0)), 200.0, places=3)
        self.assertAlmostEqual(mt.low_clock_threshold_ms(None), 200.0, places=3)

        g_stc_healthy_clk = {
            "opening_plies": 0,
            "plies": 2,
            "winner": "black",
            "end": "five",
            "moves": ["7,7", "8,8"],
            "search": [
                {"depth": 20, "score": 10, "bound": None, "clock": 75.3},
                {"depth": 20, "score": -10, "bound": None, "clock": 95.5},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_stc_healthy_clk, tc_ms=(4610.0, 46.1)), [])

        # Critical boundary (P3): 66.08 < 66.1 must preserve raw precision (not round to 66.1) while formatting as 66.1 ms.
        g_stc_boundary_clk = dict(
            g_stc_healthy_clk,
            search=[
                {"depth": 20, "score": 10, "bound": None, "clock": 66.08},
                {"depth": 20, "score": -10, "bound": None, "clock": 95.5},
            ],
        )
        evs_stc_lc = mt.detect_game_anomalies(g_stc_boundary_clk, tc_ms=(4610.0, 46.1))
        self.assertEqual([(e["kind"], e["clock_ms"]) for e in evs_stc_lc], [("low_clock", 66.08)])
        self.assertIn("clock 66.1 ms", mt.format_anomaly_event(evs_stc_lc[0]))

        # LTC near-forfeit (P2): 1 ms pre-inc -> 277.6 ms (scaled LTC) and 601.0 ms (unscaled LTC) MUST trigger,
        # while healthy steady-state endgame clocks (360 ms / 770 ms) must NOT trigger.
        g_ltc_scaled_danger = dict(
            g_stc_healthy_clk,
            search=[
                {"depth": 24, "score": 10, "bound": None, "clock": 277.6},
                {"depth": 24, "score": -10, "bound": None, "clock": 360.0},
            ],
        )
        self.assertEqual(
            [(e["kind"], e["side"], e["clock_ms"]) for e in mt.detect_game_anomalies(g_ltc_scaled_danger, tc_ms=(27660.0, 276.6))],
            [("low_clock", "black", 277.6)],
        )
        g_ltc_unscaled_danger = dict(
            g_stc_healthy_clk,
            search=[
                {"depth": 24, "score": 10, "bound": None, "clock": 601.0},
                {"depth": 24, "score": -10, "bound": None, "clock": 770.0},
            ],
        )
        self.assertEqual(
            [(e["kind"], e["side"], e["clock_ms"]) for e in mt.detect_game_anomalies(g_ltc_unscaled_danger, tc_ms=(60000.0, 600.0))],
            [("low_clock", "black", 601.0)],
        )

        tr_stc_lc = mt.MatchAnomalyTracker(cand_label="cand", base_label="base", tc_ms=(4610.0, 46.1))
        for i in range(3):
            tr_stc_lc.add_pair(
                {
                    "pair_idx": i,
                    "opening_id": f"op-lc-{i}",
                    "opening_moves": [],
                    "game_cand_black": g_stc_healthy_clk,
                    "game_cand_white": g_stc_boundary_clk,
                }
            )
        lc_warns = {w["code"]: w for w in tr_stc_lc.summarize()["warnings"]}
        self.assertIn("low_clock", lc_warns)
        self.assertEqual(lc_warns["low_clock"]["count"], 3)
        self.assertIn("66.1 ms", lc_warns["low_clock"]["detail"])

        # 5. False-positive guards: monotonic win climb, aspiration bounds ('u'/'l'), and time_forfeit
        g_clean = {
            "opening_plies": 0,
            "plies": 5,
            "winner": "black",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8", "8,7", "7,9"],
            "search": [
                {"depth": 14, "score": 379, "bound": None, "clock": 5000.0},
                {"depth": 14, "score": -350, "bound": None, "clock": 5000.0},
                {"depth": 14, "score": 1162, "bound": None, "clock": 4800.0},
                {"depth": 14, "score": -1200, "bound": None, "clock": 4800.0},
                {"depth": 14, "score": 31984, "bound": None, "clock": 4700.0},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_clean), [])

        g_bounded = {
            "opening_plies": 0,
            "plies": 4,
            "winner": "white",
            "end": "five",
            "moves": ["7,7", "8,8", "7,8", "8,7"],
            "search": [
                {"depth": 14, "score": 31980, "bound": "u"},  # upperbound fail-low, NOT a confirmed win
                {"depth": 14, "score": 500, "bound": "u"},
                {"depth": 14, "score": -31995, "bound": "l"},  # lowerbound fail-high, NOT a confirmed loss
                {"depth": 14, "score": -900, "bound": "l"},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_bounded), [])

        g_forfeit = {
            "opening_plies": 0,
            "plies": 2,
            "winner": "white",
            "end": "time_forfeit",
            "moves": ["7,7", "8,8"],
            "search": [
                {"depth": 14, "score": 31980, "bound": None, "clock": 50.0},
                {"depth": 14, "score": -31980, "bound": None, "clock": 50.0},
            ],
        }
        self.assertEqual(mt.detect_game_anomalies(g_forfeit), [])

        # 6. format_anomaly_event guards missing / non-int / bool prev_cp on phantom_win (no TypeError)
        for bad_cp in (None, "31980", True):
            txt = mt.format_anomaly_event(
                {
                    "kind": "phantom_win",
                    "severity": "high",
                    "opening_id": "op-x",
                    "engine": "cand",
                    "side": "black",
                    "prev_ply": 11,
                    "move": "7,7",
                    "prev_cp": bad_cp,
                    "end": "draw_adjudicated_score",
                    "winner": None,
                }
            )
            self.assertIn("claimed ?", txt)
        ok_txt = mt.format_anomaly_event(
            {
                "kind": "phantom_win",
                "severity": "high",
                "opening_id": "op-x",
                "engine": "cand",
                "side": "black",
                "prev_ply": 11,
                "move": "7,7",
                "prev_cp": 31980,
                "end": "draw_adjudicated_score",
                "winner": None,
            }
        )
        self.assertIn("claimed +31980", ok_txt)

    def test_match_anomaly_tracker_statistical_warnings_and_html_markdown(self):
        import dataclasses

        tracker = mt.MatchAnomalyTracker(cand_label="cand", base_label="base")
        pairs = []
        # 60 pairs: cand always wins as black & always loses as white -> extreme color_asymmetry (se_d == 0 guard!)
        # Pairs 0..2: cand (white in game b) suffers mate_flip -> 3 high events on cand vs 0 on base -> asymmetric_blunders
        # Pairs 0..3 share opening "op-fast" and end in 11 plies (<= 28) -> opening_fast_five
        # Pairs 10..25 end in draw_adjudicated_ply on game b -> >10% ply-cap draw rate
        for i in range(60):
            oid = "op-fast" if i < 4 else f"op-{i}"
            gb_moves = ["0,0", "14,14", "1,0", "14,13", "2,0", "14,12", "3,0", "14,11", "4,0"]
            ga = {
                "winner": "black",
                "end": "five",
                "plies": len(gb_moves) if i < 4 else 45,
                "opening_plies": 0,
                "moves": gb_moves,
                "search": [{"depth": 10, "score": 50, "bound": None, "nodes": 100, "ms": 2.0, "pv": []} for _ in gb_moves],
            }
            if i < 3:
                # cand is white in game_cand_white; white claims +31980 at ply 2 then flips to -31995 at ply 4
                gb_search = [
                    {"depth": 10, "score": 0, "bound": None, "nodes": 100, "ms": 2.0, "pv": []},
                    {"depth": 10, "score": 31980, "bound": None, "nodes": 100, "ms": 2.0, "pv": []},
                    {"depth": 10, "score": 0, "bound": None, "nodes": 100, "ms": 2.0, "pv": []},
                    {"depth": 10, "score": -31995, "bound": None, "nodes": 100, "ms": 2.0, "pv": []},
                ] + [{"depth": 10, "score": 0, "bound": None, "nodes": 100, "ms": 2.0, "pv": []} for _ in range(len(gb_moves) - 4)]
                gb = {
                    "winner": "black",
                    "end": "five",
                    "plies": len(gb_moves),
                    "opening_plies": 0,
                    "moves": gb_moves,
                    "search": gb_search,
                }
            elif 10 <= i < 26:
                gb = {
                    "winner": None,
                    "end": "draw_adjudicated_ply",
                    "plies": 180,
                    "opening_plies": 0,
                    "moves": gb_moves,
                    "search": [{"depth": 10, "score": 0, "bound": None, "nodes": 100, "ms": 2.0, "pv": []} for _ in gb_moves],
                }
            else:
                gb = {
                    "winner": "black",
                    "end": "five",
                    "plies": 45,
                    "opening_plies": 0,
                    "moves": gb_moves,
                    "search": [{"depth": 10, "score": 0, "bound": None, "nodes": 100, "ms": 2.0, "pv": []} for _ in gb_moves],
                }
            pa = mt.cand_points(ga, "black")
            pb = mt.cand_points(gb, "white")
            pr = {
                "pair_idx": i,
                "seq": i + 1,
                "opening_id": oid,
                "opening_moves": [],
                "pair_bin": pa + pb,
                "cand_wins": int(pa == 2) + int(pb == 2),
                "draws": int(pa == 1) + int(pb == 1),
                "cand_losses": int(pa == 0) + int(pb == 0),
                "game_cand_black": ga,
                "game_cand_white": gb,
                "elapsed_s": float(i),
            }
            pairs.append(pr)
            tracker.add_pair(pr)

        summary = tracker.summarize()
        codes = {w["code"]: w for w in summary["warnings"]}
        self.assertIn("mate_flip", codes)
        self.assertEqual(codes["mate_flip"]["severity"], "high")
        self.assertIn("cand: 3, base: 0", codes["mate_flip"]["detail"])
        self.assertIn("asymmetric_blunders", codes)
        self.assertIn("opening_fast_five", codes)
        self.assertIn("op-fast", [o["opening_id"] for o in codes["opening_fast_five"]["openings"]])
        self.assertIn("color_asymmetry", codes)
        self.assertIn("high_draw_ply_cap", codes)
        self.assertEqual(summary["high_count"], 2)
        self.assertEqual(summary["warn_count"], 3)

        # Verify PR markdown & HTML report integration
        pent = [0] * 5
        for pr in pairs:
            pent[pr["pair_bin"]] += 1
        st = mt.compute_pentanomial_sprt(
            pent,
            sum(p["cand_wins"] for p in pairs),
            sum(p["draws"] for p in pairs),
            sum(p["cand_losses"] for p in pairs),
            0.0,
            8.0,
        )
        report = {
            "preset": "stc",
            "mode": "nodes",
            "nodes": 5000,
            "movetime": 0,
            "elo0": 0.0,
            "elo1": 8.0,
            "alpha": 0.05,
            "beta": 0.05,
            "seed": 42,
            "min_pairs": 20,
            "planned_pairs": len(pairs),
            "workers": 1,
            "hash_mb": 32,
            "openings": str(mt.DEFAULT_STC_OPENINGS),
            "openings_sha256": "2" * 64,
            "nnue": None,
            "nnue_sha256": None,
            "base": "/tmp/base",
            "cand": "/tmp/cand",
            "base_sha256": "0" * 64,
            "cand_sha256": "1" * 64,
            "base_options": {"Threads": 1},
            "cand_options": {"Threads": 1},
            "sprt": dataclasses.asdict(dataclasses.replace(st, status="INCONCLUSIVE")),
            "anomalies": summary,
        }
        md = mt.render_pr_match_markdown(report)
        self.assertIn("Anomaly warnings", md)
        self.assertIn("mate_flip", md)
        self.assertIn("color_asymmetry", md)

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "games.jsonl").write_text("".join(json.dumps(p) + "\n" for p in pairs), encoding="utf-8")
            (out / "report.json").write_text(json.dumps(report), encoding="utf-8")
            html = mt.render_match_html(out).read_text(encoding="utf-8")
            self.assertIn('id="anomalies-card"', html)
            self.assertIn("仅看异常", html)
            self.assertIn('"anomalies":', html)
            self.assertIn('"anom":2', html)
            self.assertIn("e.prev_ply ?? e.ply", html)

    def test_standard_win_and_rejudge_overline_handling(self):
        # Exact 5 in a row wins under both freestyle and standard.
        exact5 = [(3, 7), (0, 0), (4, 7), (0, 2), (5, 7), (0, 4), (6, 7), (0, 6), (7, 7)]
        for k in range(1, len(exact5)):
            self.assertFalse(mt.is_rule_win(exact5[:k], "freestyle"))
            self.assertFalse(mt.is_rule_win(exact5[:k], "standard"))
        self.assertTrue(mt.is_rule_win(exact5, "freestyle"))
        self.assertTrue(mt.is_rule_win(exact5, "standard"))

        # 6 in a row (overline) wins in freestyle, does NOT win in standard; White has no prior 5-in-a-row.
        overline6 = [(2, 7), (0, 0), (3, 7), (0, 2), (4, 7), (0, 4), (6, 7), (0, 6), (7, 7), (0, 8), (5, 7)]
        for k in range(1, len(overline6)):
            self.assertFalse(mt.is_rule_win(overline6[:k], "freestyle"))
            self.assertFalse(mt.is_rule_win(overline6[:k], "standard"))
        self.assertTrue(mt.is_rule_win(overline6, "freestyle"))
        self.assertFalse(mt.is_rule_win(overline6, "standard"))

        # Crossing overline (6 horizontal + exact 5 vertical formed by the SAME move (5,7)) wins in standard,
        # with every prefix ply strictly non-winning under both rules.
        cross = [
            (2, 7), (0, 0), (3, 7), (0, 2), (4, 7), (0, 4), (6, 7), (0, 6), (7, 7), (0, 8),
            (5, 3), (1, 0), (5, 4), (1, 2), (5, 5), (1, 4), (5, 6), (1, 6), (5, 7),
        ]
        for k in range(1, len(cross)):
            self.assertFalse(mt.is_rule_win(cross[:k], "freestyle"))
            self.assertFalse(mt.is_rule_win(cross[:k], "standard"))
        self.assertTrue(mt.is_rule_win(cross, "standard"))

        # Full Standard game: opening sets up the PR #116 review overline position, Black plays (5,7)
        # forming a 6-stone overline (game MUST continue), then White completes an exact 5 along y=0.
        opening = ["2,7", "5,3", "3,7", "5,4", "4,7", "5,5", "6,7", "5,6", "7,7", "0,1", "5,2", "0,3"]
        moves = opening + ["5,7", "0,0", "14,14", "0,2", "14,13", "0,4"]
        game_std_white_wins = {
            "winner": "white",
            "end": "five",
            "plies": len(moves),
            "opening_plies": len(opening),
            "moves": moves,
        }
        w_std, probs_std = mt.rejudge_game(game_std_white_wins, opening, draw_adj=None, rule="standard")
        self.assertEqual((w_std, probs_std), ("white", []))
        # The same move sequence fails under Freestyle because ply 13 (5,7) ended the game with 6-in-a-row.
        w_free, probs_free = mt.rejudge_game(game_std_white_wins, opening, draw_adj=None, rule="freestyle")
        self.assertEqual(w_free, "black")
        self.assertTrue(any("game continued" in p for p in probs_free))

        # Forged Standard game claiming Black won on the 6-stone overline must be rejected!
        forged_overline = {
            "winner": "black",
            "end": "five",
            "plies": len(opening) + 1,
            "opening_plies": len(opening),
            "moves": opening + ["5,7"],
        }
        w_bad, probs_bad = mt.rejudge_game(forged_overline, opening, draw_adj=None, rule="standard")
        self.assertIsNone(w_bad)
        self.assertTrue(any("without five in a row" in p for p in probs_bad))

    @unittest.skipIf(bb.tomllib is None, "TOML parser unavailable")
    def test_build_books_standard_rule_support(self):
        # Standard exact-5 check vs Freestyle overline check in build_books.
        overline6 = [(2, 7), (0, 0), (3, 7), (0, 2), (4, 7), (0, 4), (6, 7), (0, 6), (7, 7), (0, 8), (5, 7)]
        self.assertTrue(bb.has_win(overline6, "freestyle"))
        self.assertFalse(bb.has_win(overline6, "standard"))
        self.assertFalse(bb.valid(overline6, "freestyle"))
        self.assertTrue(bb.valid(overline6, "standard"))

        verifier = {"executable_sha256": "a", "config_sha256": "b", "model_sha256": ["c"]}
        nodes = [1_000_000, 4_000_000]
        self.assertTrue(bb.verification_matches({"verifier": verifier, "nodes": nodes, "rule": "standard"}, verifier, nodes, rule="standard"))
        self.assertFalse(bb.verification_matches({"verifier": verifier, "nodes": nodes, "rule": "freestyle"}, verifier, nodes, rule="standard"))
        self.assertFalse(bb.verification_matches({"verifier": verifier, "nodes": nodes}, verifier, nodes, rule="standard"))

        # Verify Rapfi driver actually sends INFO rule 1 for standard and INFO rule 0 for freestyle.
        for rule_name, expected_info in (("freestyle", "INFO rule 0"), ("standard", "INFO rule 1")):
            sent_lines: list[str] = []

            class FakeProc:
                def __init__(self):
                    self.stdin = self
                    self.stdout = io.StringIO("OK\n")

                def write(self, data: str) -> int:
                    sent_lines.append(data)
                    return len(data)

                def flush(self) -> None:
                    pass

                def terminate(self) -> None:
                    pass

                def kill(self) -> None:
                    pass

                def wait(self, timeout=None) -> int:
                    return 0

            with patch.object(bb.subprocess, "Popen", return_value=FakeProc()):
                w = bb.Rapfi(Path("rapfi"), Path("."), rule=rule_name)
                w.close()
            self.assertIn(f"{expected_info}\n", sent_lines)

        # R2-P2-6: Interactive Rapfi reporting ERROR after INFO rule 1 MUST raise instead of accepting scores.
        class ErrorRapfiProc:
            def __init__(self):
                self.stdin = self
                self.stdout = io.StringIO("OK\nERROR unsupported rule\nMESSAGE Eval 12\n7,8\n")

            def write(self, data: str) -> int:
                return len(data)

            def flush(self) -> None:
                pass

            def terminate(self) -> None:
                pass

            def kill(self) -> None:
                pass

            def wait(self, timeout=None) -> int:
                return 0

        with patch.object(bb.subprocess, "Popen", return_value=ErrorRapfiProc()):
            err_rapfi = bb.Rapfi(Path("rapfi"), Path("."), rule="standard")
            try:
                with self.assertRaisesRegex(RuntimeError, "ERROR unsupported rule"):
                    err_rapfi.search([(7, 7)], 1000)
            finally:
                err_rapfi.close()

        # R2-P2-3: A 225-stone full-board draw (113 Black, 112 White, max run <= 2) is terminal and invalid.
        blacks = [(x, y) for y in range(15) for x in range(15) if (x + (y // 2)) % 2 == 0]
        whites = [(x, y) for y in range(15) for x in range(15) if (x + (y // 2)) % 2 == 1]
        self.assertEqual((len(blacks), len(whites)), (113, 112))
        full_draw = [m for pair in zip(blacks, whites) for m in pair] + [blacks[-1]]
        self.assertEqual(len(full_draw), 225)
        self.assertFalse(bb.has_win(full_draw, "freestyle"))
        self.assertFalse(bb.has_win(full_draw, "standard"))
        self.assertFalse(bb.valid(full_draw, "freestyle"))
        self.assertFalse(bb.valid(full_draw, "standard"))

        # Verify opengen_candidates passes --rule standard to Rapfi subprocess and surfaces non-zero errors.
        seen_cmds: list[list[str]] = []

        def fake_opengen_run(cmd, **kwargs):
            seen_cmds.append(list(cmd))
            out_idx = cmd.index("-o") + 1
            Path(cmd[out_idx]).write_text("h8 i9\n", encoding="utf-8")
            return bb.subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as og_tmp:
            og_dir = Path(og_tmp)
            with patch.object(bb.subprocess, "run", side_effect=fake_opengen_run), patch("builtins.print"):
                og_res = bb.opengen_candidates(Path("rapfi"), og_dir, 1, 1, 1000, rule="standard")
            self.assertEqual(len(seen_cmds), 1)
            self.assertIn("--rule", seen_cmds[0])
            self.assertEqual(seen_cmds[0][seen_cmds[0].index("--rule") + 1], "standard")
            self.assertEqual(len(og_res), 1)
            with patch.object(
                bb.subprocess,
                "run",
                side_effect=bb.subprocess.CalledProcessError(1, ["rapfi", "opengen"], output="unsupported rule"),
            ):
                with self.assertRaises(bb.subprocess.CalledProcessError):
                    bb.opengen_candidates(Path("rapfi"), og_dir, 1, 1, 1000, rule="standard")

        with tempfile.TemporaryDirectory() as dirname, ExitStack() as patches:
            root = Path(dirname)
            books, work, run = root / "bench/openings", root / "cache", root / "run"
            books.mkdir(parents=True)
            work.mkdir()
            run.mkdir()
            exe = root / "rapfi"
            exe.write_bytes(b"rapfi-std")
            (run / "config.toml").write_text('[[model.evaluator.weights]]\nweight_file = "net_std"\n', encoding="utf-8")
            (run / "net_std").write_bytes(b"std-weight")
            # Place a Freestyle LTC opening (1,5) on disk and ensure Standard STC excludes it (P2-2).
            (books / "ltc_validate_256.json").write_text(
                json.dumps({"rule": "freestyle", "openings": [{"id": "ltc-free-1", "moves": ["1,5"]}]}),
                encoding="utf-8",
            )
            for name in ("dadian_standard_f8_d10.json", "opengen_standard_0.json"):
                (work / name).write_text("[]", encoding="utf-8")
            leaked_item = {"moves": [(1, 5)], "category": "swap1", "source": "overlap-fixture"}
            ok_item = {"moves": [(7, 7)], "category": "gomocup", "source": "std-fixture"}
            patches.enter_context(patch.object(bb, "REPO", root))
            patches.enter_context(patch.object(bb, "gomocup_candidates", return_value=[leaked_item, ok_item]))
            patches.enter_context(patch.object(bb, "json_candidates", return_value=[]))
            patches.enter_context(patch.object(bb, "swap1_scan_candidates", return_value=[]))
            patches.enter_context(patch("builtins.print"))
            pool = patches.enter_context(patch.object(bb, "RapfiPool"))
            engine = Mock()
            engine.search.return_value = (12, (7, 8))
            pool.return_value.run.side_effect = lambda fn, items, label: [fn(engine, c) for c in items]
            argv = [
                "build_books.py", "--rule", "standard", "--rapfi", str(exe), "--rapfi-dir", str(run),
                "--work", str(work), "--opengen", "0", "--stc", "1", "--ltc", "0",
            ]
            patches.enter_context(patch.object(sys, "argv", argv))
            self.assertEqual(bb.main(), 0)
            pool.assert_called_once_with(exe.resolve(), run.resolve(), 48, rule="standard")
            std_book = books / "stc_standard_256.json"
            self.assertTrue(std_book.is_file())
            self.assertFalse((books / "stc_tune_256.json").exists())
            self.assertTrue((work / "verified_standard_1000000_4000000.json").is_file())
            payload = json.loads(std_book.read_text(encoding="utf-8"))
            self.assertEqual(payload["rule"], "standard")
            self.assertEqual(payload["verification"]["rule"], "standard")
            self.assertEqual(payload["openings"][0]["moves"], ["7,7"])
            self.assertEqual(payload["openings"][0]["id"], "stc-standard-001-gomocup-1ply")
            # Confirm generated Standard STC is strictly D4-disjoint from Freestyle LTC.
            mt.check_disjoint_openings(payload["openings"], books / "ltc_validate_256.json")

            # R2-P2-2 & T-R2-5: assemble() and --preserve-existing must BOTH reject locked openings
            # that D4-overlap another rule's opening book (e.g. (5,1) is D4-equivalent to (1,5)).
            with self.assertRaisesRegex(ValueError, "overlaps another rule"):
                bb.assemble(
                    [],
                    {"stc": 1, "ltc": 0, "private": 0},
                    1,
                    locked={"stc": [{"moves": [(1, 5)], "category": "swap1", "source": "x", "eval": [0, 0]}]},
                    forbidden={"other_rule": {bb.canonical([(5, 1)])}},
                )
            overlap_preserved = dict(
                payload,
                openings=[{
                    "id": "stc-standard-overlap",
                    "moves": ["5,1"],
                    "category": "swap1",
                    "source": "overlap",
                    "rapfi_eval": [0, 0],
                }],
            )
            std_book.write_text(json.dumps(overlap_preserved), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "overlaps another rule"):
                bb.main()

            # P2-3: --preserve-existing must reject mismatched top-level rule or terminal opening.
            bad_rule_book = dict(payload, rule="freestyle")
            std_book.write_text(json.dumps(bad_rule_book), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "declares rule='freestyle'"):
                bb.main()

            terminal_book = dict(
                payload,
                rule="standard",
                openings=[{
                    "id": "bad-term",
                    "moves": ["3,7", "0,0", "4,7", "0,2", "5,7", "0,4", "6,7", "0,6", "7,7"],
                    "category": "gomocup",
                    "source": "bad",
                    "rapfi_eval": [0, 0],
                }],
            )
            std_book.write_text(json.dumps(terminal_book), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "invalid/terminal standard opening"):
                bb.main()

            # write_book itself must refuse invalid/terminal openings.
            with self.assertRaisesRegex(ValueError, "invalid/terminal standard opening"):
                bb.write_book(
                    root / "bad_out.json",
                    "stc-standard",
                    [{"moves": [(3, 7), (0, 0), (4, 7), (0, 2), (5, 7), (0, 4), (6, 7), (0, 6), (7, 7)], "category": "gomocup", "source": "bad", "eval": [0, 0]}],
                    "desc",
                    {},
                    rule="standard",
                )

    def test_renju_rules_rejudge_dual_nnue_and_build_books(self):
        # 1. Overline (6-in-a-row): forbidden for Black, winning for White; exact-5 overrides forbiddenness.
        overline_owner = {(2, 7): 0, (3, 7): 0, (4, 7): 0, (6, 7): 0, (7, 7): 0}
        self.assertTrue(mt.is_renju_forbidden(overline_owner, 5, 7))
        # Adding a perpendicular exact-5 at (5,7) overrides the horizontal overline!
        exact5_override = dict(overline_owner)
        for y in (3, 4, 5, 6):
            exact5_override[(5, y)] = 0
        self.assertFalse(mt.is_renju_forbidden(exact5_override, 5, 7))
        exact5_override[(5, 7)] = 0
        self.assertTrue(mt._forms_win(exact5_override, 5, 7, 0, "renju"))
        # Pure 6-in-a-row: Black does NOT win, White DOES win.
        b6 = {**overline_owner, (5, 7): 0}
        self.assertFalse(mt._forms_win(b6, 5, 7, 0, "renju"))
        w6 = {(2, 7): 1, (3, 7): 1, (4, 7): 1, (5, 7): 1, (6, 7): 1, (7, 7): 1}
        self.assertTrue(mt._forms_win(w6, 5, 7, 1, "renju"))

        # 2. Orthogonal double-four and in-line double-four (X _ X X * X X _ X) are forbidden for Black.
        df4_ortho = {
            (4, 7): 0, (5, 7): 0, (6, 7): 0,
            (7, 4): 0, (7, 5): 0, (7, 6): 0,
        }
        self.assertTrue(mt.is_renju_forbidden(df4_ortho, 7, 7))
        df4_inline = {(3, 7): 0, (4, 7): 0, (6, 7): 0, (9, 7): 0, (10, 7): 0}
        self.assertTrue(mt.is_renju_forbidden(df4_inline, 7, 7))

        # 3. Real 3x3 + genuine 1-level & 2-level nested recursive double-three fixtures
        #    matching tests/position_tests.cpp:1734-1794 (assert recursion call_count > 1 and
        #    zero mutation of `owner`!).
        real_33 = {(5, 7): 0, (6, 7): 0, (7, 5): 0, (7, 6): 0}
        self.assertTrue(mt.is_renju_forbidden(real_33, 7, 7))

        def owner_from_seq(seq: list[tuple[int, int]]) -> dict[tuple[int, int], int]:
            return {pt: idx % 2 for idx, pt in enumerate(seq)}

        # (a) 1-level false 3x3 at (7,7): extension (6,7) is 4x4 forbidden.
        false_33_via_44 = owner_from_seq([
            (7, 5), (6, 2), (7, 6), (0, 0), (5, 7), (0, 2), (8, 7),
            (0, 4), (6, 3), (0, 6), (6, 4), (0, 8), (6, 5), (14, 0),
        ])
        # (b) 2-level nested false 3x3 at (7,7): extension (6,7) is a genuine 3x3 forbidden point.
        nested_2level_false_33 = owner_from_seq([
            (7, 5), (0, 0), (7, 6), (0, 2), (5, 7), (0, 4), (8, 7), (0, 6),
            (6, 8), (0, 8), (6, 9), (14, 0), (4, 5), (14, 2), (5, 6), (14, 4),
        ])
        # (c) 2-level nested true 3x3 at (7,7): extension (6,7) is a FALSE 3x3 -> legal -> (7,7) IS forbidden.
        nested_2level_true_33 = owner_from_seq([
            (7, 5), (1, 8), (7, 6), (0, 0), (5, 7), (0, 2), (8, 7), (0, 4),
            (6, 9), (0, 6), (6, 10), (14, 0), (4, 5), (14, 2), (5, 6), (14, 4),
            (2, 8), (14, 6), (3, 8), (14, 8), (4, 8), (14, 10),
        ])
        for label, board_owner, expected_forbid in (
            ("1-level-false-33-via-44", false_33_via_44, False),
            ("2-level-nested-false-33", nested_2level_false_33, False),
            ("2-level-nested-true-33", nested_2level_true_33, True),
        ):
            snap = dict(board_owner)
            with patch.object(mt, "is_renju_forbidden", wraps=mt.is_renju_forbidden) as spy:
                got = mt.is_renju_forbidden(board_owner, 7, 7)
                self.assertEqual(got, expected_forbid, label)
                self.assertGreater(spy.call_count, 1, f"{label} must trigger recursive is_renju_forbidden")
            self.assertEqual(board_owner, snap, f"{label} mutated owner board")

        # 4. rejudge_game under Renju: rejects Black forbidden move, accepts White overline win,
        #    and strictly validates `end == "no_legal_moves"` zugzwang termination.
        opening = ["2,7", "0,0", "3,7", "0,2", "4,7", "0,4", "6,7", "0,6", "7,7", "0,8"]
        bad_black_ol = {
            "winner": "black",
            "end": "five",
            "plies": len(opening) + 1,
            "moves": opening + ["5,7"],
        }
        w_res, probs = mt.rejudge_game(bad_black_ol, opening, draw_adj=None, rule="renju")
        self.assertIsNone(w_res)
        self.assertTrue(any("Renju forbidden move" in p for p in probs), probs)

        white_ol_op = ["0,0", "2,7", "0,2", "3,7", "0,4", "4,7", "0,6", "6,7", "0,8", "7,7", "0,10"]
        white_ol_game = {
            "winner": "white",
            "end": "five",
            "plies": len(white_ol_op) + 1,
            "moves": white_ol_op + ["5,7"],
        }
        w_res, probs = mt.rejudge_game(white_ol_game, white_ol_op, draw_adj=None, rule="renju")
        self.assertEqual(w_res, "white")
        self.assertEqual(probs, [])

        # Clean 222-ply zugzwang finish: White's 222nd move (14,7) leaves only 3 empty squares
        # {(3,0), (11,0), (3,14)}, each a 7-in-a-row Black overline -> White wins via `no_legal_moves`.
        empty_z = {(3, 0), (11, 0), (3, 14), (14, 7)}
        owner_z: dict[tuple[int, int], int] = {
            (x, y): (0 if ((x // 2) + y) % 2 == 0 else 1)
            for y in range(15)
            for x in range(15)
            if (x, y) not in empty_z
        }
        for x_b in (0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14):
            owner_z[(x_b, 0)] = 0
            owner_z[(x_b, 1)] = 1
        owner_z[(7, 0)] = 1
        for x_b in (0, 1, 2, 4, 5, 6):
            owner_z[(x_b, 14)] = 0
            owner_z[(x_b, 13)] = 1
        owner_z[(7, 14)] = 1
        bs = [pt for pt, c in owner_z.items() if c == 0]
        ws = [pt for pt, c in owner_z.items() if c == 1]
        for pt in list(owner_z.keys()):
            if len(bs) == 111 and len(ws) == 110:
                break
            x, y = pt
            if y not in (4, 6, 8, 10) or x in (0, 14):
                continue
            if len(bs) > 111 and owner_z[pt] == 0:
                owner_z[pt] = 1
                if not mt._forms_win(owner_z, x, y, 1, "renju"):
                    bs.remove(pt)
                    ws.append(pt)
                else:
                    owner_z[pt] = 0
            elif len(ws) > 110 and owner_z[pt] == 1:
                owner_z[pt] = 0
                if not mt._forms_win(owner_z, x, y, 0, "renju") and not mt.is_renju_forbidden(
                    {k: v for k, v in owner_z.items() if k != pt}, x, y
                ):
                    ws.remove(pt)
                    bs.append(pt)
                else:
                    owner_z[pt] = 1
        self.assertEqual((len(bs), len(ws)), (111, 110))
        ordered_b = [pt for pt in bs if pt[1] not in (0, 14)] + [pt for pt in bs if pt[1] in (0, 14)]
        zug_op: list[str] = []
        for i in range(110):
            zug_op.append(f"{ordered_b[i][0]},{ordered_b[i][1]}")
            zug_op.append(f"{ws[i][0]},{ws[i][1]}")
        zug_op.append(f"{ordered_b[110][0]},{ordered_b[110][1]}")
        zug_game = {
            "winner": "white",
            "end": "no_legal_moves",
            "plies": len(zug_op) + 1,
            "moves": zug_op + ["14,7"],
        }
        w_zug, probs_zug = mt.rejudge_game(zug_game, zug_op, draw_adj=None, rule="renju")
        self.assertEqual(w_zug, "white", probs_zug)
        self.assertEqual(probs_zug, [])
        # Forged `end="five"` or `winner="black"` on the zugzwang game MUST fail rejudge_game!
        for bad_patch in ({"end": "five"}, {"end": "board_full"}, {"winner": "black"}):
            _, bad_p = mt.rejudge_game({**zug_game, **bad_patch}, zug_op, draw_adj=None, rule="renju")
            self.assertTrue(bad_p, f"forged zugzwang {bad_patch} unexpectedly passed")
        # Forged `end="no_legal_moves"` when legal moves remain MUST fail rejudge_game!
        forged_nlm = {"winner": "white", "end": "no_legal_moves", "plies": 2, "moves": ["7,7", "7,8"]}
        _, nlm_p = mt.rejudge_game(forged_nlm, ["7,7"], draw_adj=None, rule="renju")
        self.assertTrue(any("no_legal_moves" in p for p in nlm_p), nlm_p)

        # 5. Dual-weight NNUE CLI/UCI/report helpers + env-over-disk precedence (R1-P3-01)
        #    + Freestyle dual-weight CTest fixture selection (R1-P2-01).
        with tempfile.TemporaryDirectory() as d:
            bw = Path(d) / "renju_black.bin.lz4"
            ww = Path(d) / "renju_white.bin.lz4"
            sw = Path(d) / "renju_single.bin.lz4"
            fw = Path(d) / "freestyle_default.bin.lz4"
            bw.write_bytes(b"black-net")
            ww.write_bytes(b"white-net")
            sw.write_bytes(b"single-net")
            fw.write_bytes(b"freestyle-net")
            s, b, w = mt.resolve_nnue_args("renju", nnue_black=str(bw), nnue_white=str(ww), auto_default=False)
            self.assertIsNone(s)
            self.assertEqual((b, w), (bw.resolve(), ww.resolve()))
            self.assertEqual(mt.nnue_cli_flags(None, b, w), ["--nnue-black", str(b), "--nnue-white", str(w)])
            self.assertEqual(mt.nnue_uci_options(None, b, w), {"NNUEBlackFile": str(b), "NNUEWhiteFile": str(w)})
            with self.assertRaises(ValueError):
                mt.resolve_nnue_args("renju", nnue=str(bw), nnue_black=str(bw), nnue_white=str(ww))
            with self.assertRaises(ValueError):
                mt.resolve_nnue_args("renju", nnue_black=str(bw))
            with self.assertRaises(ValueError):
                mt.resolve_nnue_args("renju", nnue_black="", nnue_white=str(ww))
            self.assertEqual(
                mt.resolve_nnue_args("renju", nnue_black=str(bw), nnue_white=str(ww), no_nnue=True),
                (None, None, None),
            )
            # R1-P3-01: explicit MOMOKU_NNUE_RENJU_WEIGHT env var beats auto-discovered disk pair!
            with (
                patch.dict(os.environ, {"MOMOKU_NNUE_RENJU_WEIGHT": str(sw)}, clear=False),
                patch.dict(mt.DEFAULT_NNUE_PAIR_CANDIDATES_BY_RULE, {"renju": [(bw, ww)]}),
            ):
                os.environ.pop("MOMOKU_NNUE_RENJU_BLACK_WEIGHT", None)
                os.environ.pop("MOMOKU_NNUE_RENJU_WHITE_WEIGHT", None)
                self.assertEqual(mt.resolve_nnue_args("renju", auto_default=True), (sw.resolve(), None, None))
            # R1-P2-01: Freestyle dual-weight keeps CTest NNUE search enabled via default Freestyle fixture (or nnue_black).
            with patch.object(mt, "find_default_nnue", return_value=fw.resolve()):
                self.assertEqual(
                    mt._resolve_ctest_freestyle_weight("freestyle", None, nnue_black=bw, nnue_white=ww),
                    fw.resolve(),
                )
            with patch.object(mt, "find_default_nnue", return_value=None):
                self.assertEqual(
                    mt._resolve_ctest_freestyle_weight("freestyle", None, nnue_black=bw, nnue_white=ww),
                    bw,
                )
            self.assertIsNone(mt._resolve_ctest_freestyle_weight("freestyle", None))

            good_rec = {
                "nnue": None,
                "nnue_sha256": None,
                "nnue_black": str(bw),
                "nnue_white": str(ww),
                "nnue_black_sha256": mt.sha256_file(bw),
                "nnue_white_sha256": mt.sha256_file(ww),
            }
            self.assertEqual(mt.validate_nnue_report_fields(good_rec), [])
            self.assertEqual(mt.nnue_digest_key(good_rec), ("pair", mt.sha256_file(bw), mt.sha256_file(ww)))
            self.assertTrue(mt.validate_nnue_report_fields({**good_rec, "nnue_sha256": mt.sha256_file(bw)}))
            self.assertTrue(mt.validate_nnue_report_fields({**good_rec, "nnue_white_sha256": None}))

        # 6. build_books Renju support: RULE_TO_RAPFI_ID['renju'] == 4, forbidden Black moves & White overline wins rejected.
        self.assertEqual(bb.RULE_TO_RAPFI_ID["renju"], 4)
        self.assertFalse(bb.valid([(2, 7), (0, 0), (3, 7), (0, 2), (4, 7), (0, 4), (6, 7), (0, 6), (7, 7), (0, 8), (5, 7)], "renju"))
        self.assertTrue(bb.has_win([(0, 0), (2, 7), (0, 2), (3, 7), (0, 4), (4, 7), (0, 6), (6, 7), (0, 8), (7, 7), (0, 10), (5, 7)], "renju"))
        self.assertTrue(bb.valid([(7, 7), (7, 8), (8, 8)], "renju"))

    def test_database_asset_guardrails_and_builder_helpers(self):
        """PR #45 P1-01 / P2-06 / P2-07 / P3-02: DB asset auditing, gate/SPSA/cluster blocking, and D4 builder math."""
        import importlib.util
        import scripts.momoku_cluster as mc

        # 1. P1-01: DatabaseFile is tracked in WEIGHT_ASSET_OPTIONS; gate_configuration rejects active DB or writable mode.
        self.assertIn("DatabaseFile", mt.WEIGHT_ASSET_OPTIONS)
        self.assertIn("databasefile", mt.DATABASE_OPTION_NAMES)
        self.assertIn("databasereadonly", mt.DATABASE_OPTION_NAMES)

        stc_book = mt.DEFAULT_STC_OPENINGS
        base_report = {
            "schema": "momoku-sprt-match-v3",
            "preset": "stc",
            "rule": "freestyle",
            "mode": "clock",
            "elo0": mt.PRESETS["stc"]["elo0"],
            "elo1": mt.PRESETS["stc"]["elo1"],
            "alpha": 0.05,
            "beta": 0.05,
            "seed": 20260401,
            "min_pairs": 16,
            "planned_pairs": 256,
            "workers": 1,
            "hash_mb": 64,
            "tc": mt.PRESETS["stc"]["tc"],
            "tc_ms": list(mt.parse_tc(mt.PRESETS["stc"]["tc"])),
            "tc_scale": 1.0,
            "reference_nps": mt.REFERENCE_NPS["classical"],
            "nps_probe": {"median_nps": mt.REFERENCE_NPS["classical"], "concurrency": 1, "rule": "freestyle"},
            "nnue": None,
            "nnue_sha256": None,
            "openings": str(stc_book),
            "openings_sha256": mt.sha256_file(stc_book),
            "base": "/tmp/base",
            "base_sha256": "a" * 64,
            "cand": "/tmp/cand",
            "cand_sha256": "b" * 64,
            "base_options": {"Threads": 1, "Hash": 64},
            "cand_options": {"Threads": 1, "Hash": 64},
        }
        self.assertEqual(mt.gate_configuration(base_report, "stc", stc_book), [])

        # Active DatabaseFile in official gate must be rejected.
        db_gate_rep = {
            **base_report,
            "cand_options": {"Threads": 1, "Hash": 64, "DatabaseFile": "data/freestyle15.db"},
        }
        errs = mt.gate_configuration(db_gate_rep, "stc", stc_book)
        self.assertTrue(any("DatabaseFile" in e for e in errs), errs)

        # Writable DatabaseReadonly=false must be rejected even without DatabaseFile.
        rw_gate_rep = {
            **base_report,
            "cand_options": {"Threads": 1, "Hash": 64, "DatabaseReadonly": "false"},
        }
        errs_rw = mt.gate_configuration(rw_gate_rep, "stc", stc_book)
        self.assertTrue(any("DatabaseReadonly" in e for e in errs_rw), errs_rw)

        # Explicitly unloaded sentinel `<none>` stays allowed.
        unloaded_rep = {
            **base_report,
            "cand_options": {"Threads": 1, "Hash": 64, "DatabaseFile": "<none>"},
        }
        self.assertEqual(mt.gate_configuration(unloaded_rep, "stc", stc_book), [])

        # Cluster job creation must reject per-side Database* options.
        for opt_k, opt_v in (("DatabaseFile", "data/freestyle15.db"), ("DatabaseReadonly", "false")):
            with self.assertRaises(ValueError):
                mc.reject_nnue_file_in_opts({opt_k: opt_v}, "cand_options")

        # audit_match_dir must require and verify cand_DatabaseFile_sha256 when DatabaseFile is set,
        # and reject tampered DB file or missing digest or DatabaseReadonly=false.
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            db_file = td_path / "book.db"
            db_file.write_bytes(b"fake-db-v1")
            fake_bin = td_path / "eng"
            fake_bin.write_bytes(b"bin")
            fake_openings = td_path / "openings.json"
            fake_openings.write_text(
                json.dumps({"rule": "freestyle", "openings": [{"id": "op0", "moves": ["7,7", "8,8"]}]}),
                encoding="utf-8",
            )
            meta = {
                "schema": "momoku-sprt-match-v3",
                "preset": "custom",
                "rule": "freestyle",
                "mode": "nodes",
                "nodes": 500,
                "elo0": 0.0,
                "elo1": 8.0,
                "alpha": 0.05,
                "beta": 0.05,
                "seed": 1,
                "min_pairs": 1,
                "planned_pairs": 1,
                "workers": 1,
                "hash_mb": 16,
                "base": str(fake_bin),
                "base_sha256": mt.sha256_file(fake_bin),
                "cand": str(fake_bin),
                "cand_sha256": mt.sha256_file(fake_bin),
                "openings": str(fake_openings),
                "openings_sha256": mt.sha256_file(fake_openings),
                "base_options": {"Threads": 1, "Hash": 16},
                "cand_options": {"Threads": 1, "Hash": 16, "DatabaseFile": str(db_file)},
            }
            (td_path / "games.jsonl").write_text("", encoding="utf-8")
            # Missing cand_DatabaseFile_sha256 must specifically FAIL artifact_hashes with that missing key.
            (td_path / "report.json").write_text(json.dumps(meta), encoding="utf-8")
            aud_missing = mt.audit_match_dir(td_path)
            self.assertEqual(aud_missing["status"], "FAIL")
            ah_missing = {c["name"]: c for c in aud_missing["checks"]}["artifact_hashes"]
            self.assertEqual(ah_missing["status"], "fail", ah_missing)
            self.assertIn("cand_DatabaseFile_sha256", ah_missing["detail"])

            # Valid cand_DatabaseFile + sha256 passes artifact_hashes.
            meta_ok = {
                **meta,
                "cand_DatabaseFile": str(db_file),
                "cand_DatabaseFile_sha256": mt.sha256_file(db_file),
            }
            (td_path / "report.json").write_text(json.dumps(meta_ok), encoding="utf-8")
            aud_ok = mt.audit_match_dir(td_path)
            ah_ok = {c["name"]: c for c in aud_ok["checks"]}["artifact_hashes"]
            self.assertEqual(ah_ok["status"], "pass", ah_ok)

            # [R2-P2-01] _resolve_replay_opts resolves relative DatabaseFile using verified meta pin regardless of cwd.
            rel_meta = {
                **meta_ok,
                "cand_options": {"Threads": 1, "Hash": 16, "DatabaseFile": "relative/missing_book.db"},
            }
            resolved_cand = mt._resolve_replay_opts("cand", rel_meta["cand_options"], rel_meta)
            self.assertEqual(Path(resolved_cand["DatabaseFile"]), db_file.resolve())
            with self.assertRaises(FileNotFoundError):
                mt._resolve_replay_opts(
                    "cand",
                    {"Threads": 1, "Hash": 16, "DatabaseFile": "relative/missing_book.db"},
                    {**meta, "cand_DatabaseFile": str(td_path / "deleted.db")},
                )

            # Mutating the DB file on disk must FAIL artifact_hashes!
            db_file.write_bytes(b"fake-db-v2-mutated")
            aud_mut = mt.audit_match_dir(td_path)
            ah_mut = {c["name"]: c for c in aud_mut["checks"]}["artifact_hashes"]
            self.assertEqual(ah_mut["status"], "fail", ah_mut)

            # Writable DatabaseReadonly=false must FAIL artifact_hashes even if hashes match!
            db_file.write_bytes(b"fake-db-v1")
            meta_rw = {
                **meta_ok,
                "cand_options": {"Threads": 1, "Hash": 16, "DatabaseFile": str(db_file), "DatabaseReadonly": "false"},
            }
            (td_path / "report.json").write_text(json.dumps(meta_rw), encoding="utf-8")
            aud_rw = mt.audit_match_dir(td_path)
            ah_rw = {c["name"]: c for c in aud_rw["checks"]}["artifact_hashes"]
            self.assertEqual(ah_rw["status"], "fail", ah_rw)

            # [R3-P2-01] cmd_match must fail INVALID if DatabaseFile disappears mid-match (no silent empty-DB PASS).
            match_db = td_path / "vanish.db"
            match_db.write_bytes(b"fake-db-live")
            match_out = td_path / "vanish_match"
            match_args = argparse.Namespace(
                preset="stc",
                rule="freestyle",
                base=str(fake_bin),
                cand=str(fake_bin),
                nnue=None,
                nnue_black=None,
                nnue_white=None,
                no_nnue=True,
                openings=str(fake_openings),
                mode="nodes",
                nodes=500,
                movetime=250,
                tc=None,
                tc_scale=None,
                reference_nps=None,
                draw_adj_ply=None,
                draw_adj_count=None,
                draw_adj_score=None,
                draw_adj_grace_ply=None,
                no_draw_adj=True,
                elo0=0.0,
                elo1=8.0,
                alpha=0.05,
                beta=0.05,
                seed=1,
                min_pairs=1,
                max_pairs=1,
                workers=1,
                hash_mb=16,
                watchdog=30.0,
                base_opt=[],
                cand_opt=[f"DatabaseFile={match_db}"],
                output=str(match_out),
                live_report=False,
            )

            valid_moves = ["7,7", "8,8", "7,8", "8,9", "7,9", "8,10", "7,10", "8,11", "7,11"]
            valid_search = [
                {"depth": 1, "seldepth": 1, "nodes": 10, "score": 0, "bound": None, "pv": [mv], "ms": 1.0}
                for mv in valid_moves[2:]
            ]

            def make_valid_pair():
                game_rec = {
                    "winner": "black",
                    "end": "five",
                    "plies": 9,
                    "opening_plies": 2,
                    "moves": list(valid_moves),
                    "search": [dict(entry) for entry in valid_search],
                }
                return {
                    "pair_idx": 0,
                    "opening_id": "op0",
                    "opening_moves": ["7,7", "8,8"],
                    "game_cand_black": game_rec,
                    "game_cand_white": {**game_rec, "moves": list(valid_moves), "search": [dict(e) for e in valid_search]},
                    "cand_wins": 1,
                    "draws": 0,
                    "cand_losses": 1,
                    "pair_bin": 2,
                }

            # [Sec 7.3 & R5-P2-01] Clean baseline control FIRST: valid per-ply telemetry must audit PASS,
            # and engines must receive an isolated staged DatabaseFile copy matching the recorded SHA-256
            # while report.json records the original path & digest (and staging dir is cleaned up after exit).
            clean_db = td_path / "clean.db"
            clean_db.write_bytes(b"fake-db-clean")
            clean_out = td_path / "clean_match"
            clean_args = argparse.Namespace(**{**vars(match_args), "cand_opt": [f"DatabaseFile={clean_db}"], "output": str(clean_out)})
            seen_staged_paths: list[Path] = []

            def clean_play_pair(*args, **_kwargs):
                cand_opts_arg = args[5]
                staged_p = Path(cand_opts_arg["DatabaseFile"])
                seen_staged_paths.append(staged_p)
                self.assertNotEqual(staged_p.resolve(), clean_db.resolve())
                self.assertTrue(staged_p.is_file())
                self.assertEqual(mt.sha256_file(staged_p), mt.sha256_file(clean_db))
                return make_valid_pair()

            with patch.object(mt, "play_opening_pair", side_effect=clean_play_pair):
                rc_clean = mt.cmd_match(clean_args)
            self.assertEqual(rc_clean, 0)
            self.assertEqual(len(seen_staged_paths), 1)
            self.assertFalse(seen_staged_paths[0].exists(), "staged match DB copy must be cleaned up after cmd_match")
            clean_rep = json.loads((clean_out / "report.json").read_text(encoding="utf-8"))
            clean_audit = json.loads((clean_out / "audit.json").read_text(encoding="utf-8"))
            self.assertEqual(clean_rep["sprt"]["status"], "INCONCLUSIVE")
            self.assertEqual(clean_rep["cand_options"]["DatabaseFile"], str(clean_db.resolve()))
            self.assertEqual(clean_audit["status"], "PASS", clean_audit)

            # [R6-P2-01] Deterministic replay in audit_match_dir(..., replay > 0) must ALSO stage a verified private
            # copy of DatabaseFile, never read the mutable original path, and fail closed if the file mutates before staging!
            replay_staged_paths: list[Path] = []
            replay_orig_bytes = clean_db.read_bytes()

            def fake_replay_single_game(_opening, _b_bin, _w_bin, b_opts, w_opts, *_a, **_kw):
                db_opt = b_opts.get("DatabaseFile") or w_opts.get("DatabaseFile")
                self.assertIsNotNone(db_opt)
                staged_rp = Path(str(db_opt))
                replay_staged_paths.append(staged_rp)
                self.assertNotEqual(staged_rp.resolve(), clean_db.resolve())
                self.assertEqual(staged_rp.read_bytes(), replay_orig_bytes)
                # Mutating the live original file during replay must not affect the staged snapshot!
                clean_db.write_bytes(b"live-update-during-replay")
                return {"moves": list(valid_moves), "end": "five", "winner": "black"}

            with patch.object(mt, "play_single_game", side_effect=fake_replay_single_game):
                replay_audit = mt.audit_match_dir(clean_out, replay=2, replay_workers=1)
            self.assertEqual(replay_audit["status"], "PASS", replay_audit)
            self.assertEqual(len(replay_staged_paths), 2)
            self.assertFalse(replay_staged_paths[0].exists(), "replay staged DB copy must be cleaned up after audit")
            # Now clean_db contains mutated bytes -> a subsequent audit fails artifact_hashes; restore clean_db
            # and verify mutation between artifact_hashes and replay staging is also rejected!
            clean_db.write_bytes(replay_orig_bytes)
            orig_copyfile = mt.shutil.copyfile

            def mutate_on_stage_copy(src, dst, *a, **kw):
                Path(dst).write_bytes(b"mutated-before-replay-stage")
                return dst

            with (
                patch.object(mt.shutil, "copyfile", side_effect=mutate_on_stage_copy),
                patch.object(mt, "play_single_game", side_effect=fake_replay_single_game),
            ):
                bad_stage_audit = mt.audit_match_dir(clean_out, replay=2, replay_workers=1)
            self.assertEqual(bad_stage_audit["status"], "FAIL", bad_stage_audit)
            det_check = next(c for c in bad_stage_audit["checks"] if c["name"] == "determinism_replay")
            self.assertEqual(det_check["status"], "fail", det_check)
            self.assertIn("replay not started (0/2 games attempted)", det_check["detail"])
            self.assertIn("staging failed", det_check["detail"])
            self.assertNotIn("games not reproduced", det_check["detail"])

            # [R7-P3-01] Mutating the staged copy DURING replay must report all games matched + asset verification failed.
            def tamper_staged_during_replay(_opening, _b_bin, _w_bin, b_opts, w_opts, *_a, **_kw):
                db_opt = b_opts.get("DatabaseFile") or w_opts.get("DatabaseFile")
                self.assertIsNotNone(db_opt)
                Path(str(db_opt)).write_bytes(b"tampered-staged-copy")
                return {"moves": list(valid_moves), "end": "five", "winner": "black"}

            with patch.object(mt, "play_single_game", side_effect=tamper_staged_during_replay):
                tampered_replay_audit = mt.audit_match_dir(clean_out, replay=2, replay_workers=1)
            self.assertEqual(tampered_replay_audit["status"], "FAIL", tampered_replay_audit)
            det_tamper = next(c for c in tampered_replay_audit["checks"] if c["name"] == "determinism_replay")
            self.assertEqual(det_tamper["status"], "fail", det_tamper)
            self.assertIn("2/2 games matched, but replay asset verification failed", det_tamper["detail"])
            self.assertIn("staged copy modified during replay", det_tamper["detail"])
            self.assertNotIn("games not reproduced", det_tamper["detail"])

            # [R5-P1-03] audit_match_dir() must distinguish missing remote files (PASS when other hashes verify)
            # from existing files that fail with PermissionError / OSError (MUST FAIL closed!).
            orig_sha256 = mt.sha256_file

            def perm_err_on_db(p: Path) -> str:
                if Path(p).resolve() == clean_db.resolve():
                    raise PermissionError("access denied on existing db")
                return orig_sha256(p)

            with patch.object(mt, "sha256_file", side_effect=perm_err_on_db):
                perm_audit = mt.audit_match_dir(clean_out)
            self.assertEqual(perm_audit["status"], "FAIL", perm_audit)
            perm_hash_check = next(c for c in perm_audit["checks"] if c["name"] == "artifact_hashes")
            self.assertEqual(perm_hash_check["status"], "fail", perm_hash_check)
            self.assertIn("failed to read recorded files", perm_hash_check["detail"])
            self.assertIn("cand_DatabaseFile", perm_hash_check["detail"])

            # Remote-host missing file (exists() == False on cand_DatabaseFile) keeps PASS while binaries verify.
            clean_db.unlink()
            remote_audit = mt.audit_match_dir(clean_out)
            self.assertEqual(remote_audit["status"], "PASS", remote_audit)
            remote_hash_check = next(c for c in remote_audit["checks"] if c["name"] == "artifact_hashes")
            self.assertEqual(remote_hash_check["status"], "pass", remote_hash_check)
            self.assertIn("not on this host: cand_DatabaseFile", remote_hash_check["detail"])

            # Mid-match vanishing recorded DB must still produce INVALID report.json even with valid telemetry.
            def fake_play_pair(*_args, **_kwargs):
                match_db.unlink(missing_ok=True)
                return make_valid_pair()

            with patch.object(mt, "play_opening_pair", side_effect=fake_play_pair):
                rc_vanish = mt.cmd_match(match_args)
            self.assertNotEqual(rc_vanish, 0)
            vanish_rep = json.loads((match_out / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(vanish_rep["sprt"]["status"], "INVALID")
            self.assertTrue(any("cand_DatabaseFile" in e for e in vanish_rep["run_errors"]), vanish_rep["run_errors"])

            # [R4-P2-02] UciEngine.configure must immediately reject a missing DatabaseFile (even if restored later).
            fake_eng = mt.UciEngine.__new__(mt.UciEngine)
            fake_eng.send = lambda _cmd: None
            fake_eng.wait = lambda _prefix, allow_info_string=False: []
            with self.assertRaises(FileNotFoundError):
                fake_eng.configure({"Threads": 1, "Hash": 16, "DatabaseFile": str(td_path / "transient_missing.db")})

            # [R4-P3-02 & Sec 7.3] Post-match sha256 OSError during asset recheck must emit INVALID report.json & FAIL audit.json.
            oserr_db = td_path / "oserr.db"
            oserr_db.write_bytes(b"fake-db-oserr")
            oserr_out = td_path / "oserr_match"
            oserr_args = argparse.Namespace(**{**vars(match_args), "cand_opt": [f"DatabaseFile={oserr_db}"], "output": str(oserr_out)})
            sha_calls = {"n": 0}

            def flaky_sha256(p: Path) -> str:
                if Path(p).resolve() == oserr_db.resolve():
                    sha_calls["n"] += 1
                    if sha_calls["n"] >= 2:
                        raise FileNotFoundError("gone on open")
                return orig_sha256(p)

            def ok_play_pair(*_args, **_kwargs):
                return make_valid_pair()

            with (
                patch.object(mt, "play_opening_pair", side_effect=ok_play_pair),
                patch.object(mt, "sha256_file", side_effect=flaky_sha256),
            ):
                rc_oserr = mt.cmd_match(oserr_args)
            self.assertNotEqual(rc_oserr, 0)
            self.assertTrue((oserr_out / "report.json").is_file())
            self.assertTrue((oserr_out / "audit.json").is_file())
            oserr_rep = json.loads((oserr_out / "report.json").read_text(encoding="utf-8"))
            oserr_audit = json.loads((oserr_out / "audit.json").read_text(encoding="utf-8"))
            self.assertEqual(oserr_rep["sprt"]["status"], "INVALID")
            self.assertEqual(oserr_audit["status"], "FAIL")
            self.assertTrue(any("unreadable after match" in e for e in oserr_rep["run_errors"]), oserr_rep["run_errors"])

            # [R5-P1-03] PermissionError occurring ONLY during cmd_match()'s auto-audit (after post-match check succeeds)
            # must fail cmd_match() with rc != 0 and persist FAIL audit.json (never downgrade to missing/PASS).
            audit_perm_db = td_path / "audit_perm.db"
            audit_perm_db.write_bytes(b"fake-db-audit-perm")
            audit_perm_out = td_path / "audit_perm_match"
            audit_perm_args = argparse.Namespace(
                **{**vars(match_args), "cand_opt": [f"DatabaseFile={audit_perm_db}"], "output": str(audit_perm_out)}
            )
            audit_sha_calls = {"n": 0}

            def audit_only_perm_err(p: Path) -> str:
                if Path(p).resolve() == audit_perm_db.resolve():
                    audit_sha_calls["n"] += 1
                    # Call 1 = pre-match hash, Call 2 = post-match recheck, Call 3 = auto-audit hash.
                    if audit_sha_calls["n"] >= 3:
                        raise PermissionError("denied during auto-audit")
                return orig_sha256(p)

            with (
                patch.object(mt, "play_opening_pair", side_effect=ok_play_pair),
                patch.object(mt, "sha256_file", side_effect=audit_only_perm_err),
            ):
                rc_audit_perm = mt.cmd_match(audit_perm_args)
            self.assertNotEqual(rc_audit_perm, 0)
            ap_audit = json.loads((audit_perm_out / "audit.json").read_text(encoding="utf-8"))
            self.assertEqual(ap_audit["status"], "FAIL", ap_audit)
            ap_hash_check = next(c for c in ap_audit["checks"] if c["name"] == "artifact_hashes")
            self.assertEqual(ap_hash_check["status"], "fail", ap_hash_check)
            self.assertIn("failed to read recorded files", ap_hash_check["detail"])

        # [R2-P1-01] Legacy SQLite cluster jobs with Database* options must be invalidated on startup,
        # blocked from dispatch, and rejected on result submission (SPRT + tournament).
        with tempfile.TemporaryDirectory() as td:
            db_sqlite = Path(td) / "cluster_legacy.sqlite"
            cdb = mc.ClusterStore(db_sqlite)
            now = mc.utc_now()
            sprt_cfg = {
                "rule": "freestyle",
                "use_nnue": False,
                "base_ref": "master",
                "cand_ref": "HEAD",
                "base_opts": {"Threads": 1, "Hash": 32},
                "cand_opts": {"Threads": 1, "Hash": 32, "DatabaseFile": "data/freestyle15.db"},
            }
            tourn_cfg = {
                "rule": "freestyle",
                "use_nnue": False,
                "participants": [
                    {"label": "a", "ref": "master", "opts": {"Threads": 1, "Hash": 32}},
                    {"label": "b", "ref": "HEAD", "opts": {"Threads": 1, "Hash": 32, "DatabaseReadonly": "false"}},
                ],
                "matchups": [{"matchup_id": 0, "p1": 0, "p2": 1}],
            }
            # 1a. Insert pre-upgrade SPRT + tournament jobs directly into SQLite, then re-open ClusterStore (upgrade).
            try:
                with cdb._tx():
                    cdb.conn.execute(
                        "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, config_json, summary_json, created_at) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("legacy-sprt", "legacy-sprt", "sprt", "running", 0, 1, json.dumps(sprt_cfg), "{}", now),
                    )
                    cdb.conn.execute(
                        "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state, lease_epoch) "
                        "VALUES (?, 0, 0, 0, 'op0', '[[7,7],[8,8]]', 'pending', 0)",
                        ("legacy-sprt",),
                    )
                    cdb.conn.execute(
                        "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, config_json, summary_json, created_at) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("legacy-tourn", "legacy-tourn", "tournament", "queued", 0, 1, json.dumps(tourn_cfg), "{}", now),
                    )
                    cdb.conn.execute(
                        "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state, lease_epoch) "
                        "VALUES (?, 0, 0, 0, 'op0', '[[7,7],[8,8]]', 'pending', 0)",
                        ("legacy-tourn",),
                    )
            finally:
                cdb.conn.close()

            upgraded = mc.ClusterStore(db_sqlite)
            try:
                for jid in ("legacy-sprt", "legacy-tourn"):
                    row = upgraded.conn.execute("SELECT status, fault_reason FROM jobs WHERE job_id=?", (jid,)).fetchone()
                    self.assertEqual(row["status"], "INVALID")
                    self.assertIn("database", row["fault_reason"].lower())
                    trow = upgraded.conn.execute("SELECT state FROM tasks WHERE job_id=? AND task_idx=0", (jid,)).fetchone()
                    self.assertEqual(trow["state"], "cancelled")

                # 1b. Runtime defense-in-depth: even if injected post-startup, claim_tasks and submit_results refuse!
                with upgraded._tx():
                    upgraded.conn.execute(
                        "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, config_json, summary_json, created_at) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("live-db-job", "live-db-job", "sprt", "queued", 10, 1, json.dumps(sprt_cfg), "{}", now),
                    )
                    upgraded.conn.execute(
                        "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state, lease_epoch) "
                        "VALUES (?, 0, 0, 0, 'op0', '[[7,7],[8,8]]', 'pending', 0)",
                        ("live-db-job",),
                    )
                claimed = upgraded.claim_tasks("w1", 1, 1, has_nnue=False)
                self.assertIsNone(claimed["job"])
                live_row = upgraded.conn.execute("SELECT status FROM jobs WHERE job_id='live-db-job'").fetchone()
                self.assertEqual(live_row["status"], "INVALID")

                with upgraded._tx():
                    upgraded.conn.execute(
                        "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, config_json, summary_json, created_at) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("inflight-db-job", "inflight-db-job", "sprt", "running", 10, 1, json.dumps(sprt_cfg), "{}", now),
                    )
                    upgraded.conn.execute(
                        "INSERT INTO tasks (job_id, task_idx, matchup_id, pair_idx, opening_id, opening_moves_json, state, lease_worker, lease_epoch) "
                        "VALUES (?, 0, 0, 0, 'op0', '[[7,7],[8,8]]', 'leased', 'w1', 1)",
                        ("inflight-db-job",),
                    )
                sub = upgraded.submit_results(
                    "w1",
                    "inflight-db-job",
                    [{"task_idx": 0, "lease_epoch": 1, "pair_bin": 2}],
                )
                self.assertEqual(sub["accepted"], 0)
                self.assertEqual(sub["rejected"], 1)
                self.assertEqual(sub["job_status"], "INVALID")
                inf_row = upgraded.conn.execute("SELECT status FROM jobs WHERE job_id='inflight-db-job'").fetchone()
                self.assertEqual(inf_row["status"], "INVALID")
            finally:
                upgraded.conn.close()

        # 2. P2-06 / P2-07 / P3-02 / R2-P2-03 / R2-P2-04 / R2-P3-01: build_freestyle_db.py helpers.
        spec = importlib.util.spec_from_file_location(
            "build_freestyle_db_mod",
            Path(__file__).resolve().parents[1] / "scripts" / "openings" / "build_freestyle_db.py",
        )
        assert spec is not None and spec.loader is not None
        bfdb = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bfdb)

        # Exact P2-06 counterexample: [(7,7),(7,6)] best=(7,5) -> D4-equivalent [(7,7),(8,7)] must map to (9,7)!
        rec_a = {"moves": [(7, 7), (7, 6)], "best": [7, 5]}
        mapped = bfdb.mapped_best_for([(7, 7), (8, 7)], rec_a)
        self.assertEqual(mapped, (9, 7))
        self.assertEqual(
            bfdb.pos_key([(7, 7), (8, 7), mapped]),
            bfdb.pos_key([(7, 7), (7, 6), (7, 5)]),
        )

        # [R2-P3-01] Mate token parsing & regex consistency with strict token boundary.
        self.assertEqual(bfdb.parse_rapfi_eval("+M10"), ("l", 29990))
        self.assertEqual(bfdb.parse_rapfi_eval("-M10"), ("w", -29990))
        self.assertEqual(bfdb.parse_rapfi_eval("M10"), ("l", 29990))
        m_plain = bfdb.DEPTH_EVAL_RE.search("MESSAGE Depth 12-21 | Eval M10 | Speed 100")
        self.assertIsNotNone(m_plain)
        self.assertEqual(m_plain.groups(), ("12", "M10"))
        self.assertIsNotNone(bfdb.DEPTH_EVAL_RE.search("MESSAGE Depth 12-21 | Eval +M10"))
        self.assertIsNone(bfdb.DEPTH_EVAL_RE.search("MESSAGE Depth 12-21 | Eval +M10foo | Speed 100"))
        self.assertIsNone(bfdb.DEPTH_EVAL_RE.search("MESSAGE Depth 12-21 | Eval 1.5 | Speed 100"))
        with self.assertRaises(ValueError):
            bfdb.parse_rapfi_eval("not-a-number")

        # [R2-P2-04] Strict validate_db_record rejects floats, 3-tuples, strings, dicts, bools, and bad values.
        for bad_rec in (
            {"moves": [(7, 7), (7, 7)], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [(7, 7)], "best": [7, 7], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [(7, 7)], "label": "none\nquit", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [[7.9, 7]], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [[7, 7, 99]], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": ["76"], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [{"x": 7, "y": 7}], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [(7, 7)], "best": [True, 8], "label": "none", "value": 0, "depth": 5, "bound": "exact"},
            {"moves": [(7, 7)], "label": "none", "value": True, "depth": 5, "bound": "exact"},
        ):
            self.assertIsNone(bfdb.validate_db_record(bad_rec), bad_rec)
        valid_rec = bfdb.validate_db_record(
            {"moves": [(7, 7)], "best": [8, 8], "label": "none", "value": -200, "depth": 12, "bound": "exact"}
        )
        self.assertIsNotNone(valid_rec)

        # [R2-P2-04] merge_cached_replies filters out-of-bounds/malformed/occupied cached entries before count check.
        merged, ok = bfdb.merge_cached_replies(
            [(7, 7)],
            {"nodes": 1000, "replies": [[99, 99], ["bad", 1], [7, 7], [8, 8], [8, 8], [7, 8]]},
            1000,
            [],
        )
        self.assertTrue(ok)
        self.assertEqual(merged, [(8, 8), (7, 8)])
        merged_bad, ok_bad = bfdb.merge_cached_replies([(7, 7)], {"nodes": "not-int", "replies": [[8, 8]]}, 100, [])
        self.assertFalse(ok_bad)
        self.assertEqual(merged_bad, [])

        # [R2-P2-04 & R3-P3-02] verify_momoku_db_build_receipt enforces exact order, incrementing put counts,
        # exact path, record count, dirty=0, and compress flag.
        tmp_p = Path("/tmp/test_build.db")
        good_stdout = (
            "info string db put ok records 1\n"
            "info string db put ok records 2\n"
            f"info string db saved {tmp_p} records 2\n"
            f"info string db loaded {tmp_p} records 2 dirty 0 readonly 1 compress 1\n"
        )
        bfdb.verify_momoku_db_build_receipt(good_stdout, tmp_p, 2, compress=True)
        for bad_stdout in (
            good_stdout.replace("dirty 0", "dirty 1"),
            good_stdout.replace("compress 1", "compress 0"),
            good_stdout.replace(str(tmp_p), "/tmp/other.db"),
            good_stdout.replace(f"db saved {tmp_p} records 2", f"db saved {tmp_p} records 1"),
            good_stdout.replace(f"db loaded {tmp_p} records 2", f"db loaded {tmp_p} records 1"),
            # Swapped order (loaded before saved before put) and bogus put records count
            (
                f"info string db loaded {tmp_p} records 2 dirty 0 readonly 1 compress 1\n"
                f"info string db saved {tmp_p} records 2\n"
                "info string db put ok records 99\n"
                "info string db put ok records 99\n"
            ),
            good_stdout.replace("db put ok records 2", "db put ok records 99"),
        ):
            with self.assertRaises(RuntimeError):
                bfdb.verify_momoku_db_build_receipt(bad_stdout, tmp_p, 2, compress=True)

        # [R3-P3-01 & R4-P3-03] derive_empty_board() lifts mate & draw cleanly and skips non-evaluation labels.
        mate_center = {
            str(bfdb.pos_key([(7, 7)])): {
                "moves": [(7, 7)],
                "label": "w",
                "value": -29990,
                "depth": 12,
                "bound": "exact",
                "nodes": 100,
            }
        }
        bfdb.derive_empty_board(mate_center)
        derived_empty = mate_center[str(bfdb.pos_key([]))]
        self.assertEqual(
            (derived_empty["label"], derived_empty["value"], derived_empty["depth"], derived_empty["bound"]),
            ("l", 29989, 13, "exact"),
        )
        self.assertEqual(
            bfdb.lift_child_eval({"label": "d", "value": 0, "depth": 12, "bound": "exact"}),
            ("d", 0, 13, "exact"),
        )
        # [R5-P3-02] Lifted depth must stay clamped to YXDB 13-bit max (8191) and remain valid under validate_db_record().
        for raw_depth, expected_depth in ((8190, 8191), (8191, 8191)):
            for lbl, val in (("d", 0), ("none", 42)):
                lifted = bfdb.lift_child_eval({"label": lbl, "value": val, "depth": raw_depth, "bound": "exact"})
                self.assertEqual(lifted[2], expected_depth)
                edge_map = {
                    str(bfdb.pos_key([(7, 7)])): {
                        "moves": [(7, 7)],
                        "label": lbl,
                        "value": val,
                        "depth": raw_depth,
                        "bound": "exact",
                        "nodes": 100,
                    }
                }
                bfdb.derive_empty_board(edge_map)
                empty_rec = edge_map[str(bfdb.pos_key([]))]
                self.assertEqual(empty_rec["depth"], expected_depth)
                self.assertIsNotNone(
                    bfdb.validate_db_record(empty_rec),
                    f"derived empty record at raw_depth={raw_depth} label={lbl} must pass validate_db_record",
                )
        for non_eval in ("null", "x", "!"):
            with self.assertRaises(ValueError):
                bfdb.lift_child_eval({"label": non_eval, "value": 0, "depth": 12, "bound": "none"})
            skip_map = {
                str(bfdb.pos_key([(7, 7)])): {
                    "moves": [(7, 7)],
                    "label": non_eval,
                    "value": 0,
                    "depth": 0,
                    "bound": "none",
                    "nodes": 0,
                }
            }
            bfdb.derive_empty_board(skip_map)
            self.assertNotIn(str(bfdb.pos_key([])), skip_map)

        # [R2-P2-03] atomic_write_json writes cleanly using unique temp file and leaves no .tmp artifacts behind.
        with tempfile.TemporaryDirectory() as td:
            jpath = Path(td) / "cache.json"
            bfdb.atomic_write_json(jpath, {"ok": True})
            self.assertEqual(json.loads(jpath.read_text(encoding="utf-8")), {"ok": True})
            self.assertEqual([p.name for p in Path(td).iterdir()], ["cache.json"])

        # [T9-04 & R9-P2-03] Mocked RapfiAnalyst.analyze(): picks last MESSAGE line; unscored replies lift child
        # evaluations ONLY when the move is independently provably forced (unique opponent 5-in-a-row threat with no
        # own immediate 5-in-a-row win), rejecting arbitrary non-forced unscored replies!
        analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        analyst.send = lambda _cmd: None
        analyst._board = lambda _moves: None
        # Forced defense position: Black has 3 stones at (0,0)-(2,0) + distant (14,14) (NO immediate Black win);
        # White has 4 in a row at (0,2)-(3,2) -> UNIQUE immediate White 5-in-a-row square is (4,2).
        forced_pos = [(0, 0), (0, 2), (1, 0), (1, 2), (2, 0), (2, 2), (14, 14), (3, 2)]
        # Non-forced counterexample (R9-P2-03): Black ALREADY has immediate win at (4,0), so unscored (7,7) is NOT forced!
        win_available_pos = [(0, 0), (0, 2), (1, 0), (1, 2), (2, 0), (2, 2), (3, 0), (3, 2)]
        self.assertTrue(bfdb.is_provably_forced_move(forced_pos, (4, 2)))
        self.assertFalse(bfdb.is_provably_forced_move(forced_pos, (7, 7)))
        self.assertFalse(bfdb.is_provably_forced_move(win_available_pos, (7, 7)))
        self.assertFalse(bfdb.is_provably_forced_move(win_available_pos, (4, 2)))
        self.assertFalse(bfdb.is_provably_forced_move([(7, 7)], (8, 8)))

        scripted_responses = iter([
            [
                "MESSAGE Depth 8-12 | Eval +10",
                "MESSAGE Depth 14-24 | Eval -M8 | Speed 500",
                "8,8",
            ],
            # Truly unique forced defense (4,2) without MESSAGE -> recurses into child (+120 @ d10 -> -120 @ d11)
            ["4,2"],
            ["MESSAGE Depth 10-16 | Eval +120", "6,6"],
            # Negative control 1 (R9-P2-03): Black has immediate win (4,0), unscored (7,7) must return None (NOT fake loss)!
            ["7,7"],
            # Negative control 2 (T9-04): 224 legal replies after [(7,7)], unscored (8,8) must return None!
            ["8,8"],
        ])
        analyst._until = lambda _pred, timeout=900.0: next(scripted_responses)
        r_multi = analyst.analyze([(7, 7)], 1000)
        self.assertIsNotNone(r_multi)
        self.assertEqual((r_multi["label"], r_multi["value"], r_multi["depth"], r_multi["best"]), ("w", -29992, 14, [8, 8]))
        r_forced = analyst.analyze(forced_pos, 1000)
        self.assertIsNotNone(r_forced)
        self.assertEqual((r_forced["label"], r_forced["value"], r_forced["depth"], r_forced["best"]), ("none", -120, 11, [4, 2]))
        self.assertIsNone(
            analyst.analyze(win_available_pos, 1000),
            "R9-P2-03: unscored non-forced reply when side-to-move has immediate win must return None",
        )
        self.assertIsNone(
            analyst.analyze([(7, 7)], 1000),
            "T9-04: unscored reply on non-forced 1-stone position must return None",
        )

        # [R7-P2-03] Cache manifest identity binding + analysis-only label validation in build_freestyle_db.py.
        for ok_lbl in ("none", "w", "l", "d"):
            self.assertIsNotNone(
                bfdb.validate_analysis_record(
                    {"moves": [(7, 7)], "label": ok_lbl, "value": 0, "depth": 5, "bound": "exact", "nodes": 1000}
                )
            )
        for bad_rec in (
            {"moves": [(7, 7)], "label": "x", "value": 0, "depth": 5, "bound": "exact", "nodes": 1000},
            {"moves": [(7, 7)], "label": "!", "value": 0, "depth": 5, "bound": "exact", "nodes": 1000},
            {"moves": [(7, 7)], "label": "null", "value": 0, "depth": 5, "bound": "none", "nodes": 1000},
            {"moves": [(7, 7)], "label": "none", "value": 0, "depth": 0, "bound": "exact", "nodes": 1000},
            {"moves": [(7, 7)], "label": "none", "value": 0, "depth": 5, "bound": "exact", "nodes": 0},
        ):
            self.assertIsNone(bfdb.validate_analysis_record(bad_rec), f"must reject non-analysis cache rec {bad_rec}")

        with tempfile.TemporaryDirectory() as td:
            root_td = Path(td)
            rapfi_a = root_td / "rapfi_a"
            rapfi_b = root_td / "rapfi_b"
            rapfi_a.write_bytes(b"rapfi-binary-v1")
            rapfi_b.write_bytes(b"rapfi-binary-v2")
            dir_a = root_td / "dir_a"
            dir_a.mkdir()
            (dir_a / "model.bin.lz4").write_bytes(b"mix9-weights-v1")
            (dir_a / "config.toml").write_text('model_file = "model.bin.lz4"\n', encoding="utf-8")

            m1 = bfdb.build_cache_manifest(rapfi_a, dir_a)
            m2 = bfdb.build_cache_manifest(rapfi_b, dir_a)
            self.assertNotEqual(m1, m2, "changing Rapfi binary must change cache manifest")
            (dir_a / "model.bin.lz4").write_bytes(b"mix9-weights-v2")
            m3 = bfdb.build_cache_manifest(rapfi_a, dir_a)
            self.assertNotEqual(m1, m3, "in-place model weight replacement must change cache manifest")
            (dir_a / "model.bin.lz4").write_bytes(b"mix9-weights-v1")
            (dir_a / "config.toml").write_text('model_file = "model.bin.lz4"\n# tweaked\n', encoding="utf-8")
            m4 = bfdb.build_cache_manifest(rapfi_a, dir_a)
            self.assertNotEqual(m1, m4, "editing config.toml must change cache manifest")

            # Full main() resume check: matching manifest reuses cached anchors; switching Rapfi/config
            # invalidates evaluated.json + replies_cache.json and forces fresh AnalystPool.run() evaluation!
            work_dir = root_td / "work"
            work_dir.mkdir()
            anchors = (
                [c["moves"] for c in bfdb.bb.swap1_scan_candidates()]
                + [[(7, 7), (7, 6)], [(7, 7), (8, 6)]]
                + bfdb.bb.standard_26_openings()
            )
            cached_evals = [
                {
                    "moves": mv,
                    "best": None,
                    "label": "none",
                    "value": 10,
                    "depth": 12,
                    "bound": "exact",
                    "nodes": 50_000_000,
                }
                for mv in anchors
            ]
            # Include a poisoned manual control label ('x') that must be dropped even when manifest matches.
            cached_evals.append(
                {
                    "moves": [(0, 0), (1, 1)],
                    "best": None,
                    "label": "x",
                    "value": 0,
                    "depth": 1,
                    "bound": "exact",
                    "nodes": 50_000_000,
                }
            )
            manifest_a = bfdb.build_cache_manifest(rapfi_a, dir_a)
            bfdb.atomic_write_json(work_dir / "evaluated.json", {"manifest": manifest_a, "records": cached_evals})
            bfdb.atomic_write_json(
                work_dir / "replies_cache.json",
                {"manifest": manifest_a, "replies": {str([(7, 7)]): {"replies": [[8, 8]], "nodes": 5000}}},
            )

            run_calls: list[int] = []

            class StopAfterStage1(Exception):
                pass

            class FakePool:
                def __init__(self, _exe, _wd, _size):
                    pass

                def run(self, _fn, items, _label, on_result=None):
                    run_calls.append(len(items))
                    return [
                        {
                            "moves": mv,
                            "best": None,
                            "label": "none",
                            "value": 20,
                            "depth": 12,
                            "bound": "exact",
                            "nodes": 50_000_000,
                        }
                        for mv in items
                    ]

                def close(self):
                    pass

            seen_checkpoint_maps: list[dict[str, Any]] = []

            def fake_write_db(_momoku, eval_map, _out, compress=True):
                seen_checkpoint_maps.append(dict(eval_map))
                raise StopAfterStage1()

            def invoke_main(rapfi_bin: Path, rdir: Path) -> None:
                argv = [
                    "build_freestyle_db.py",
                    "--rapfi",
                    str(rapfi_bin),
                    "--rapfi-dir",
                    str(rdir),
                    "--momoku",
                    str(root_td / "momoku"),
                    "--work",
                    str(work_dir),
                    "--output",
                    str(root_td / "out.db"),
                    "--profile",
                    "flagship",
                ]
                with (
                    patch.object(sys, "argv", argv),
                    patch.object(bfdb, "AnalystPool", FakePool),
                    patch.object(bfdb, "write_yxdb_via_momoku", side_effect=fake_write_db),
                ):
                    with self.assertRaises(StopAfterStage1):
                        bfdb.main()

            # Run 1: matching per-file manifest -> 0 AnalystPool.run() calls, 64 anchors kept, poisoned 'x' dropped!
            invoke_main(rapfi_a, dir_a)
            self.assertEqual(run_calls, [])
            self.assertEqual(len(seen_checkpoint_maps[-1]), 64)
            self.assertNotIn(str(bfdb.pos_key([(0, 0), (1, 1)])), seen_checkpoint_maps[-1])

            # Run 2: switch to rapfi_b -> per-file manifest mismatch invalidates cache -> all 64 anchors re-evaluated!
            invoke_main(rapfi_b, dir_a)
            self.assertEqual(run_calls, [64])
            self.assertEqual(len(seen_checkpoint_maps[-1]), 64)
            # And the newly saved replies_cache.json is bound to rapfi_b's manifest with stale rapfi_a replies cleared!
            saved_replies = json.loads((work_dir / "replies_cache.json").read_text(encoding="utf-8"))
            self.assertEqual(saved_replies["manifest"], bfdb.build_cache_manifest(rapfi_b, dir_a))
            self.assertEqual(saved_replies["replies"], {})

            # Run 3: legacy unmanifested list evaluated.json -> rejected -> re-evaluates all 64!
            run_calls.clear()
            bfdb.atomic_write_json(work_dir / "evaluated.json", cached_evals)
            invoke_main(rapfi_b, dir_a)
            self.assertEqual(run_calls, [64])

            # [R8-P2-01] Model in Rapfi executable directory (absent in config dir) + extensionless model names +
            # unparseable config.toml must all invalidate/disable cache reuse!
            exe_dir = root_td / "bin_dir"
            cfg_dir = root_td / "cfg_dir"
            exe_dir.mkdir()
            cfg_dir.mkdir()
            rapfi_exe = exe_dir / "pbrain-rapfi"
            rapfi_exe.write_bytes(b"rapfi-exe-bytes")
            (exe_dir / "mix.bin.lz4").write_bytes(b"exe-dir-model-v1")
            (cfg_dir / "config.toml").write_text(
                '[[model.evaluator.weights]]\nweight_file = "mix.bin.lz4"\n',
                encoding="utf-8",
            )
            me1 = bfdb.build_cache_manifest(rapfi_exe, cfg_dir)
            self.assertIsNotNone(me1)
            bfdb.atomic_write_json(work_dir / "evaluated.json", {"manifest": me1, "records": cached_evals})
            bfdb.atomic_write_json(work_dir / "replies_cache.json", {"manifest": me1, "replies": {}})
            # Replace model inside exe_dir in-place -> manifest MUST change and main() MUST re-evaluate all 64!
            (exe_dir / "mix.bin.lz4").write_bytes(b"exe-dir-model-v2")
            me2 = bfdb.build_cache_manifest(rapfi_exe, cfg_dir)
            self.assertNotEqual(me1, me2, "R8-P2-01: replacing model in exe.parent must change cache manifest")
            run_calls.clear()
            invoke_main(rapfi_exe, cfg_dir)
            self.assertEqual(run_calls, [64])

            # Extensionless weight file in config dir replaced in-place -> manifest MUST change!
            (cfg_dir / "black").write_bytes(b"extensionless-black-v1")
            (cfg_dir / "config.toml").write_text(
                '[[model.evaluator.weights]]\nweight_file_black = "black"\n',
                encoding="utf-8",
            )
            mext1 = bfdb.build_cache_manifest(rapfi_exe, cfg_dir)
            (cfg_dir / "black").write_bytes(b"extensionless-black-v2")
            mext2 = bfdb.build_cache_manifest(rapfi_exe, cfg_dir)
            self.assertIsNotNone(mext1)
            self.assertNotEqual(mext1, mext2, "R8-P2-01: replacing extensionless weight file must change cache manifest")

            # [R10-P2-02 & T10-05H] Unparseable config.toml OR missing tomllib -> manifest is None -> main() MUST fail
            # closed (raise RuntimeError, 0 pool.run() calls, 0 cache/DB writes) rather than bypassing drift checks!
            (cfg_dir / "config.toml").write_text("invalid = [unclosed\n", encoding="utf-8")
            self.assertIsNone(bfdb.build_cache_manifest(rapfi_exe, cfg_dir))
            bfdb.atomic_write_json(work_dir / "evaluated.json", {"manifest": None, "records": cached_evals})
            run_calls.clear()
            argv_unverifiable = [
                "build_freestyle_db.py",
                "--rapfi",
                str(rapfi_exe),
                "--rapfi-dir",
                str(cfg_dir),
                "--momoku",
                str(root_td / "momoku"),
                "--work",
                str(work_dir),
                "--output",
                str(root_td / "out_unverifiable.db"),
                "--profile",
                "flagship",
            ]
            with (
                patch.object(sys, "argv", argv_unverifiable),
                patch.object(bfdb, "AnalystPool", FakePool),
                patch.object(bfdb, "write_yxdb_via_momoku", side_effect=fake_write_db),
            ):
                with self.assertRaises(RuntimeError):
                    bfdb.main()
            self.assertEqual(run_calls, [], "R10-P2-02: corrupt config.toml must fail closed before AnalystPool")

            # Also verify tomllib=None fails closed even with valid config.toml (no None==None drift bypass!).
            (cfg_dir / "config.toml").write_text('model_file = "black"\n', encoding="utf-8")
            with (
                patch.object(bfdb, "tomllib", None),
                patch.object(sys, "argv", argv_unverifiable),
                patch.object(bfdb, "AnalystPool", FakePool),
                patch.object(bfdb, "write_yxdb_via_momoku", side_effect=fake_write_db),
            ):
                with self.assertRaises(RuntimeError):
                    bfdb.main()
            self.assertEqual(run_calls, [], "R10-P2-02: missing tomllib must fail closed before AnalystPool")

            # [R10-P2-01 & T10-05G] Legacy CACHE_SCHEMA_VERSION=1 cache containing bogus v1 unscored `w` records
            # must be rejected by CACHE_SCHEMA_VERSION=2 and force full 64-anchor re-evaluation!
            self.assertGreaterEqual(bfdb.CACHE_SCHEMA_VERSION, 2)
            v1_manifest = dict(bfdb.build_cache_manifest(rapfi_exe, cfg_dir))
            v1_manifest["cache_schema_version"] = 1
            v1_poisoned_records = [
                {
                    "moves": [(0, 0), (0, 2), (1, 0), (1, 2), (2, 0), (2, 2), (3, 0), (3, 2)],
                    "best": [7, 7],
                    "label": "w",
                    "value": -29998,
                    "depth": 2,
                    "bound": "exact",
                    "nodes": 50_000_000,
                },
                {
                    "moves": [(7, 7)],
                    "best": [8, 8],
                    "label": "w",
                    "value": -29991,
                    "depth": 11,
                    "bound": "exact",
                    "nodes": 50_000_000,
                },
            ]
            bfdb.atomic_write_json(work_dir / "evaluated.json", {"manifest": v1_manifest, "records": v1_poisoned_records})
            run_calls.clear()
            invoke_main(rapfi_exe, cfg_dir)
            self.assertEqual(run_calls, [64], "R10-P2-01: v1 poisoned cache must be rejected and all 64 re-evaluated")
            center_rec = seen_checkpoint_maps[-1][str(bfdb.pos_key([(7, 7)]))]
            self.assertEqual(center_rec["label"], "none", "R10-P2-01: poisoned v1 center 'w' record must not survive")

            # [R9-P2-01] Relative `--rapfi-dir` must resolve to the exact same absolute `config.toml` in BOTH
            # build_cache_manifest() and RapfiAnalyst subprocess Popen arguments (never `models/models/config.toml`)!
            rel_dir = root_td / "rel_models"
            rel_dir.mkdir()
            (rel_dir / "config.toml").write_text('model_file = "m.bin"\n', encoding="utf-8")
            (rel_dir / "m.bin").write_bytes(b"rel-model-v1")
            captured_popen: list[tuple[list[str], Path]] = []

            class DummyProc:
                def __init__(self, reply: str = "OK"):
                    self.stdin = io.StringIO()
                    self.stdout = io.StringIO(reply + "\n")
                    self.waited = 0
                    self.killed = 0

                def wait(self, timeout=None):
                    self.waited += 1
                    return 0

                def kill(self):
                    self.killed += 1

            def fake_popen(cmd, cwd=None, **_kw):
                captured_popen.append((list(cmd), Path(cwd)))
                return DummyProc("OK")

            orig_cwd = Path.cwd()
            try:
                os.chdir(root_td)
                m_rel = bfdb.build_cache_manifest(rapfi_a, Path("rel_models"))
                m_abs = bfdb.build_cache_manifest(rapfi_a, rel_dir.resolve())
                self.assertEqual(m_rel, m_abs)
                with patch.object(bfdb.subprocess, "Popen", side_effect=fake_popen):
                    ra_rel = bfdb.RapfiAnalyst(rapfi_a, Path("rel_models"))
                    ra_rel.close()
            finally:
                os.chdir(orig_cwd)
            self.assertEqual(len(captured_popen), 1)
            cmd_used, cwd_used = captured_popen[0]
            self.assertEqual(cwd_used, rel_dir.resolve())
            self.assertEqual(Path(cmd_used[2]), (rel_dir / "config.toml").resolve())
            self.assertTrue(Path(cmd_used[2]).is_absolute())

            # [R9-P2-02] Replacing model weights during AnalystPool.__init__() OR during pool.run() must raise
            # RuntimeError, close the pool, and refuse to write mixed-model results under the old manifest!
            (rel_dir / "m.bin").write_bytes(b"model-A")
            work_r9 = root_td / "work_r9"
            work_r9.mkdir()
            pool_closed_flags: list[bool] = []

            class SwapOnInitPool:
                def __init__(self, _exe, wd, _size):
                    (Path(wd) / "m.bin").write_bytes(b"model-B")

                def run(self, _fn, items, _label, on_result=None):
                    raise AssertionError("pool.run() must not execute when manifest changed during pool init")

                def close(self):
                    pool_closed_flags.append(True)

            argv_r9 = [
                "build_freestyle_db.py",
                "--rapfi",
                str(rapfi_a),
                "--rapfi-dir",
                str(rel_dir),
                "--momoku",
                str(root_td / "momoku"),
                "--work",
                str(work_r9),
                "--output",
                str(root_td / "out_r9.db"),
                "--profile",
                "flagship",
            ]
            with (
                patch.object(sys, "argv", argv_r9),
                patch.object(bfdb, "AnalystPool", SwapOnInitPool),
                patch.object(bfdb, "write_yxdb_via_momoku", side_effect=fake_write_db),
            ):
                with self.assertRaises(RuntimeError):
                    bfdb.main()
            self.assertEqual(pool_closed_flags, [True], "R9-P2-02: pool must still be closed on manifest drift")
            self.assertFalse((work_r9 / "evaluated.json").exists(), "R9-P2-02: must not write cache on init drift")

            # Also verify drift during pool.run() before save_eval_cache() refuses to overwrite cache!
            (rel_dir / "m.bin").write_bytes(b"model-A")
            pool_closed_flags.clear()

            class SwapOnRunPool:
                def __init__(self, _exe, wd, _size):
                    self.wd = Path(wd)

                def run(self, _fn, items, _label, on_result=None):
                    (self.wd / "m.bin").write_bytes(b"model-B")
                    return [
                        {
                            "moves": mv,
                            "best": None,
                            "label": "none",
                            "value": 99,
                            "depth": 12,
                            "bound": "exact",
                            "nodes": 50_000_000,
                        }
                        for mv in items
                    ]

                def close(self):
                    pool_closed_flags.append(True)

            with (
                patch.object(sys, "argv", argv_r9),
                patch.object(bfdb, "AnalystPool", SwapOnRunPool),
                patch.object(bfdb, "write_yxdb_via_momoku", side_effect=fake_write_db),
            ):
                with self.assertRaises(RuntimeError):
                    bfdb.main()
            self.assertEqual(pool_closed_flags, [True])
            self.assertFalse((work_r9 / "evaluated.json").exists(), "R9-P2-02: must not write cache on mid-run drift")

            # [R9-P3-01] Partial AnalystPool startup failure (worker 1 OK, worker 2 ERROR startup) must close and
            # reap BOTH worker 1 and worker 2 before propagating RuntimeError!
            spawned_procs: list[DummyProc] = []
            replies_seq = iter(["OK", "ERROR startup"])

            def fake_pool_popen(_cmd, **_kw):
                proc = DummyProc(next(replies_seq))
                spawned_procs.append(proc)
                return proc

            with patch.object(bfdb.subprocess, "Popen", side_effect=fake_pool_popen):
                with self.assertRaises(RuntimeError):
                    bfdb.AnalystPool(rapfi_a, rel_dir, 2)
            self.assertEqual(len(spawned_procs), 2)
            for idx, proc in enumerate(spawned_procs):
                self.assertIn("END\n", proc.stdin.getvalue(), f"R9-P3-01: worker {idx} must receive END on cleanup")
                self.assertGreaterEqual(proc.waited, 1, f"R9-P3-01: worker {idx} must be reaped via wait()")

            # [R10-P2-03 & T10-05I] If a required Stage 1 anchor (e.g. [(7,7)]) fails evaluation (analyze()->None),
            # main() must retry and raise RuntimeError BEFORE calling write_yxdb_via_momoku (no incomplete DB!).
            (rel_dir / "m.bin").write_bytes(b"model-A")
            work_missing = root_td / "work_missing_anchor"
            work_missing.mkdir()
            missing_db_writes: list[int] = []
            missing_attempts: list[int] = []

            class MissingCenterPool:
                def __init__(self, _exe, _wd, _size):
                    pass

                def run(self, _fn, items, _label, on_result=None):
                    missing_attempts.append(len(items))
                    out = []
                    for mv in items:
                        if mv == [(7, 7)]:
                            out.append(None)
                        else:
                            out.append(
                                {
                                    "moves": mv,
                                    "best": None,
                                    "label": "none",
                                    "value": 12,
                                    "depth": 12,
                                    "bound": "exact",
                                    "nodes": 50_000_000,
                                }
                            )
                    return out

                def close(self):
                    pass

            argv_missing = [
                "build_freestyle_db.py",
                "--rapfi",
                str(rapfi_a),
                "--rapfi-dir",
                str(rel_dir),
                "--momoku",
                str(root_td / "momoku"),
                "--work",
                str(work_missing),
                "--output",
                str(root_td / "out_missing.db"),
                "--profile",
                "flagship",
            ]
            with (
                patch.object(sys, "argv", argv_missing),
                patch.object(bfdb, "AnalystPool", MissingCenterPool),
                patch.object(
                    bfdb,
                    "write_yxdb_via_momoku",
                    side_effect=lambda *_a, **_kw: missing_db_writes.append(1),
                ),
            ):
                with self.assertRaises(RuntimeError):
                    bfdb.main()
            self.assertEqual(missing_db_writes, [], "R10-P2-03: must never publish incomplete DB checkpoint")
            self.assertEqual(missing_attempts, [64, 1, 1], "R10-P2-03: must retry missing required anchor before failing")

            # [R10-P3-01] write_yxdb_via_momoku() must deterministically kill() and reap the momoku child process
            # when communicate() raises TimeoutExpired!
            class TimeoutMomokuProc:
                def __init__(self):
                    self.stdin = io.StringIO()
                    self.stdout = io.StringIO()
                    self.stderr = io.StringIO()
                    self.killed = 0
                    self.comm_calls = 0
                    self.returncode = 0

                def communicate(self, _inp=None, timeout=None):
                    self.comm_calls += 1
                    if self.comm_calls == 1:
                        raise bfdb.subprocess.TimeoutExpired(cmd=["momoku"], timeout=timeout or 300)
                    return ("", "")

                def kill(self):
                    self.killed += 1

            timeout_proc = TimeoutMomokuProc()
            sample_eval_map = {
                str(bfdb.pos_key([(7, 7)])): {
                    "moves": [(7, 7)],
                    "best": None,
                    "label": "none",
                    "value": -350,
                    "depth": 20,
                    "bound": "exact",
                    "nodes": 1000,
                }
            }
            with patch.object(bfdb.subprocess, "Popen", return_value=timeout_proc):
                with self.assertRaises(bfdb.subprocess.TimeoutExpired):
                    bfdb.write_yxdb_via_momoku(root_td / "momoku", sample_eval_map, root_td / "timeout_out.db", True)
            self.assertEqual(timeout_proc.killed, 1, "R10-P3-01: timed-out momoku process must be killed")
            self.assertEqual(timeout_proc.comm_calls, 2, "R10-P3-01: timed-out momoku process must be reaped")

            # [R11-P3-01] If proc.kill() itself raises OSError during cleanup, we must still reap via
            # communicate()/wait() and preserve the original TimeoutExpired exception (not replace it with OSError).
            class KillErrorMomokuProc(TimeoutMomokuProc):
                def kill(self):
                    self.killed += 1
                    raise OSError("process already exited")

            kill_err_proc = KillErrorMomokuProc()
            with patch.object(bfdb.subprocess, "Popen", return_value=kill_err_proc):
                with self.assertRaises(bfdb.subprocess.TimeoutExpired) as ctx:
                    bfdb.write_yxdb_via_momoku(root_td / "momoku", sample_eval_map, root_td / "timeout_out2.db", True)
            self.assertEqual(kill_err_proc.killed, 1, "R11-P3-01: kill() must be attempted once")
            self.assertEqual(kill_err_proc.comm_calls, 2, "R11-P3-01: post-kill communicate() must still run to reap")
            if hasattr(ctx.exception, "__notes__"):
                self.assertTrue(any("kill() failed" in n for n in ctx.exception.__notes__))

        # [R13-P3-01] RapfiAnalyst.close() and AnalystPool.close() must survive kill() OSError without
        # replacing the original exception or skipping cleanup of remaining pool engines.
        class FailingKillProc:
            def __init__(self):
                self.wait_calls = 0
                self.kill_calls = 0

            def wait(self, timeout=None):
                self.wait_calls += 1
                if self.wait_calls == 1:
                    raise bfdb.subprocess.TimeoutExpired(cmd=["rapfi"], timeout=timeout or 5)
                return 0

            def kill(self):
                self.kill_calls += 1
                raise OSError("process already gone")

        eng1 = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        eng1.p = FailingKillProc()
        eng1.send = lambda _cmd: None
        eng2_closed = []
        eng2 = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        eng2.close = lambda: eng2_closed.append(1)

        pool = bfdb.AnalystPool.__new__(bfdb.AnalystPool)
        pool.engines = bfdb.queue.Queue()
        pool.engines.put(eng1)
        pool.engines.put(eng2)
        with self.assertRaises(RuntimeError) as pool_exc:
            try:
                raise RuntimeError("original analysis failure")
            finally:
                pool.close()
        self.assertIn("original analysis failure", str(pool_exc.exception))
        self.assertEqual(eng1.p.kill_calls, 1, "R13-P3-01: first engine kill() must be attempted")
        self.assertEqual(eng1.p.wait_calls, 2, "R13-P3-01: first engine wait() must still run in finally")
        self.assertEqual(eng2_closed, [1], "R13-P3-01: remaining pool engines must still be closed")
        self.assertTrue(pool.engines.empty(), "R13-P3-01: pool queue must be fully drained")

        # [R13-P3-02] Submitting results against a historical CANCELLED forbidden-DB cluster job must
        # persist status='INVALID' in SQLite so response and DB terminal state stay consistent.
        with tempfile.TemporaryDirectory() as ctd:
            cstore = mc.ClusterStore(Path(ctd) / "cluster_r13.db")
            try:
                bad_cfg = {
                    "kind": "sprt",
                    "rule": "freestyle",
                    "preset": "stc",
                    "base_opts": {"Threads": 1, "Hash": 16, "DatabaseReadonly": "true"},
                    "cand_opts": {"Threads": 1, "Hash": 16},
                }
                cstore.conn.execute(
                    "INSERT INTO jobs (job_id, name, kind, status, priority, required_threads, created_at, "
                    "finished_at, config_json, summary_json, fault_reason) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (
                        "job-r13-cancelled",
                        "r13-cancelled",
                        "sprt",
                        "CANCELLED",
                        0,
                        1,
                        1.0,
                        2.0,
                        json.dumps(bad_cfg),
                        "{}",
                        "",
                    ),
                )
                cstore.conn.commit()
                resp = cstore.submit_results("w-test", "job-r13-cancelled", [])
                self.assertEqual(resp["job_status"], "INVALID")
                row = cstore.conn.execute("SELECT status FROM jobs WHERE job_id=?", ("job-r13-cancelled",)).fetchone()
                self.assertEqual(row["status"], "INVALID", "R13-P3-02: SQLite job status must match response INVALID")
            finally:
                cstore.close()

        # [R8-P2-02] RapfiAnalyst._until() and analyze() must reject ERROR / UNKNOWN protocol responses even when
        # followed by valid MESSAGE + coordinate output (never silently cache failed analyses).
        for err_line in ("ERROR model unavailable", "UNKNOWN INFO max_node 50000000", "ERROR invalid YXBLOCK"):
            err_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
            err_analyst.send = lambda _cmd: None
            err_analyst._board = lambda _moves: None
            err_analyst.lines = bfdb.queue.Queue()
            for ln in (err_line, "MESSAGE Depth 5-7 | Eval 120", "8,8"):
                err_analyst.lines.put(ln)
            with self.assertRaises(RuntimeError):
                err_analyst.analyze([(7, 7)], 50_000_000)

    def test_rapfi_analyst_reader_failure_and_pool_reuse(self):
        """[R14-P3-01, R15-P3-01, R16-P3-01 & T15-02, T16-02] Pure-memory reader error/EOF, broken stdin, and pool reuse."""
        import importlib.util
        import threading
        import time

        spec = importlib.util.spec_from_file_location(
            "build_freestyle_db_reader_mod",
            Path(__file__).resolve().parents[1] / "scripts" / "openings" / "build_freestyle_db.py",
        )
        assert spec is not None and spec.loader is not None
        bfdb = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bfdb)

        class FailFastQueue(bfdb.queue.Queue):
            """Never block for 900s if a regression causes _until() to wait on an empty queue."""

            def get(self, block=True, timeout=None):
                try:
                    return super().get(block=False)
                except bfdb.queue.Empty:
                    raise AssertionError(f"T16-02: unexpected blocking wait on empty queue (timeout={timeout})") from None

        class DummyProc:
            def __init__(self, stdout_obj, stdin_obj=None):
                self.stdin = io.StringIO() if stdin_obj is None else stdin_obj
                self.stdout = stdout_obj

        # 1) UnicodeDecodeError: 1st AND repeated subsequent _until() calls fail immediately with chained cause.
        bad_utf8_as_gbk = io.TextIOWrapper(io.BytesIO("中\n".encode("utf-8")), encoding="gbk", errors="strict")
        dec_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        dec_analyst._read_error = None
        dec_analyst._reader_closed = False
        dec_analyst.lines = FailFastQueue()
        dec_analyst.p = DummyProc(bad_utf8_as_gbk)
        dec_analyst._read()
        self.assertEqual(dec_analyst.lines.qsize(), 1, "R14-P3-01: _read() must enqueue None sentinel on decode error")
        for attempt in range(3):
            with self.assertRaises(RuntimeError) as dec_ctx:
                dec_analyst._until(lambda ln: ln == "OK", timeout=900.0)
            self.assertIsInstance(
                dec_ctx.exception.__cause__,
                UnicodeDecodeError,
                f"R15-P3-01: decode failure cause must persist on call #{attempt + 1}",
            )

        # 2) OSError in reader: repeated _until() calls fail immediately with OSError cause.
        class FailingStdout:
            def __iter__(self):
                raise OSError("broken pipe")

        io_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        io_analyst._read_error = None
        io_analyst._reader_closed = False
        io_analyst.lines = FailFastQueue()
        io_analyst.p = DummyProc(FailingStdout())
        io_analyst._read()
        for attempt in range(3):
            with self.assertRaises(RuntimeError) as io_ctx:
                io_analyst._until(lambda ln: ln == "OK", timeout=900.0)
            self.assertIsInstance(
                io_ctx.exception.__cause__,
                OSError,
                f"R15-P3-01: OSError cause must persist on call #{attempt + 1}",
            )

        # 2b) [R16-P3-01 & T16-02] Once reader has failed, analyze() must reject immediately BEFORE writing
        # to stdin (0 bytes written on writable StringIO, and BrokenPipeError on closed stdin never masks the
        # original reader OSError!).
        for _ in range(3):
            with self.assertRaises(RuntimeError) as no_write_ctx:
                io_analyst.analyze([(7, 7)], 1000)
            self.assertIsInstance(no_write_ctx.exception.__cause__, OSError)
        self.assertEqual(io_analyst.p.stdin.tell(), 0, "R16-P3-01: failed analyst must not write commands to stdin")

        class BrokenPipeStdin:
            def write(self, _data):
                raise BrokenPipeError("child exited")

            def flush(self):
                raise BrokenPipeError("child exited")

        pipe_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        pipe_analyst._read_error = None
        pipe_analyst._reader_closed = False
        pipe_analyst.lines = FailFastQueue()
        pipe_analyst.p = DummyProc(FailingStdout(), stdin_obj=BrokenPipeStdin())
        pipe_analyst._read()
        with self.assertRaises(RuntimeError) as pipe_ctx:
            pipe_analyst.analyze([(7, 7)], 1000)
        self.assertIsInstance(
            pipe_ctx.exception.__cause__,
            OSError,
            "R16-P3-01: closed stdin BrokenPipeError must not mask original reader OSError",
        )
        self.assertNotIsInstance(pipe_ctx.exception.__cause__, BrokenPipeError)

        # 2c) [T17-02] Direct send() guard discrimination tests (bypassing analyze() entry check):
        #   (i) Recorded reader error -> direct send("BOARD") raises original OSError with 0 bytes written.
        direct_send_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        direct_orig_err = OSError("reader died before send")
        direct_send_analyst._read_error = direct_orig_err
        direct_send_analyst._reader_closed = True
        direct_send_analyst._eof_seen = False
        direct_send_analyst.lines = FailFastQueue()
        direct_send_analyst.p = DummyProc(io.StringIO(""))
        with self.assertRaises(RuntimeError) as ds_ctx:
            direct_send_analyst.send("BOARD")
        self.assertIs(ds_ctx.exception.__cause__, direct_orig_err)
        self.assertEqual(direct_send_analyst.p.stdin.tell(), 0, "T17-02(i): send() pre-check must write 0 bytes")

        #   (ii) Reader fails mid-write() and stdin.write() raises BrokenPipeError -> send() recovers original error.
        write_race_err = OSError("reader died during write")
        write_race_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        write_race_analyst._read_error = None
        write_race_analyst._reader_closed = False
        write_race_analyst._eof_seen = False
        write_race_analyst.lines = FailFastQueue()

        class WriteRaceStdin:
            def write(self, _data):
                write_race_analyst._read_error = write_race_err
                write_race_analyst._reader_closed = True
                raise BrokenPipeError("write broken")

            def flush(self):
                pass

        write_race_analyst.p = DummyProc(io.StringIO(""), stdin_obj=WriteRaceStdin())
        with self.assertRaises(RuntimeError) as wr_ctx:
            write_race_analyst.send("BOARD")
        self.assertIs(wr_ctx.exception.__cause__, write_race_err)

        #   (iii) Reader fails mid-flush() and stdin.flush() raises BrokenPipeError -> send() recovers original error.
        flush_race_err = OSError("reader died during flush")
        flush_race_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        flush_race_analyst._read_error = None
        flush_race_analyst._reader_closed = False
        flush_race_analyst._eof_seen = False
        flush_race_analyst.lines = FailFastQueue()

        class FlushRaceStdin:
            def write(self, _data):
                return len(_data)

            def flush(self):
                flush_race_analyst._read_error = flush_race_err
                flush_race_analyst._reader_closed = True
                raise BrokenPipeError("flush broken")

        flush_race_analyst.p = DummyProc(io.StringIO(""), stdin_obj=FlushRaceStdin())
        with self.assertRaises(RuntimeError) as fl_ctx:
            flush_race_analyst.send("BOARD")
        self.assertIs(fl_ctx.exception.__cause__, flush_race_err)

        # 3) Normal EOF: repeated _until() calls immediately raise 'exited unexpectedly' (no cause).
        eof_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        eof_analyst._read_error = None
        eof_analyst._reader_closed = False
        eof_analyst.lines = FailFastQueue()
        eof_analyst.p = DummyProc(io.StringIO(""))
        eof_analyst._read()
        for _ in range(3):
            with self.assertRaises(RuntimeError) as eof_ctx:
                eof_analyst._until(lambda ln: ln == "OK", timeout=900.0)
            self.assertIn("exited unexpectedly", str(eof_ctx.exception))
            self.assertIsNone(eof_ctx.exception.__cause__)

        # 4) Queued valid output before EOF is still drained in FIFO order before EOF error surfaces.
        drain_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        drain_analyst._read_error = None
        drain_analyst._reader_closed = False
        drain_analyst.lines = FailFastQueue()
        drain_analyst.p = DummyProc(io.StringIO("OK\n"))
        drain_analyst._read()
        self.assertEqual(drain_analyst._until(lambda ln: ln == "OK", timeout=900.0), ["OK"])
        with self.assertRaises(RuntimeError) as post_drain_ctx:
            drain_analyst._until(lambda ln: ln == "OK", timeout=900.0)
        self.assertIn("exited unexpectedly", str(post_drain_ctx.exception))

        # 5) Genuine timeout raises TimeoutError (not raw queue.Empty).
        to_analyst = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        to_analyst._read_error = None
        to_analyst._reader_closed = False
        to_analyst.lines = bfdb.queue.Queue()
        with self.assertRaises(TimeoutError):
            to_analyst._until(lambda ln: ln == "OK", timeout=0.02)

        # 6) [R15-P3-01, R16-P3-01 & T15-02, T16-02] AnalystPool.run() with 2 engines and 3 tasks: engine #1 stays
        # busy until engine #2 (reader OSError + BrokenPipeStdin + FailFastQueue) is returned and reused by task #3.
        # Task #3 must fail IMMEDIATELY with RuntimeError(cause=OSError) without writing or blocking!
        good_eng = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        good_eng._read_error = None
        good_eng._reader_closed = False
        good_eng.lines = FailFastQueue()
        good_eng.p = DummyProc(io.StringIO(""))

        bad_eng = bfdb.RapfiAnalyst.__new__(bfdb.RapfiAnalyst)
        bad_eng._read_error = None
        bad_eng._reader_closed = False
        bad_eng.lines = FailFastQueue()
        bad_eng.p = DummyProc(FailingStdout(), stdin_obj=BrokenPipeStdin())
        bad_eng._read()

        pool = bfdb.AnalystPool.__new__(bfdb.AnalystPool)
        pool.size = 2
        pool.engines = bfdb.queue.Queue()
        pool.engines.put(good_eng)
        pool.engines.put(bad_eng)

        bad_seen_count = 0
        bad_errors: list[BaseException] = []
        bad_count_lock = threading.Lock()
        release_good = threading.Event()
        task3_started_on_bad = threading.Event()

        def pool_fn(eng, item):
            nonlocal bad_seen_count
            if eng is good_eng:
                release_good.wait(timeout=2.0)
                return {"item": item, "ok": True}
            with bad_count_lock:
                bad_seen_count += 1
                call_no = bad_seen_count
            if call_no >= 2:
                task3_started_on_bad.set()
            try:
                eng.analyze([(7, 7)], 1000)
            except BaseException as exc:
                with bad_count_lock:
                    bad_errors.append(exc)
                if call_no >= 2:
                    release_good.set()
                raise

        t0 = time.monotonic()
        with self.assertRaises(RuntimeError) as pool_err:
            pool.run(pool_fn, ["t1", "t2", "t3"], "r15-pool-reuse")
        elapsed = time.monotonic() - t0
        self.assertLess(elapsed, 2.0, "R15-P3-01: reused broken engine in AnalystPool must fail immediately")
        self.assertIsInstance(pool_err.exception.__cause__, OSError)
        self.assertNotIsInstance(pool_err.exception.__cause__, BrokenPipeError)
        self.assertTrue(task3_started_on_bad.is_set(), "T15-02 precondition: bad engine must be reused by task #3")
        self.assertGreaterEqual(len(bad_errors), 2)
        for err in bad_errors:
            self.assertIsInstance(err, RuntimeError)
            self.assertIsInstance(err.__cause__, OSError)
            self.assertNotIsInstance(err.__cause__, BrokenPipeError)

        # 7) Pure-memory RapfiAnalyst.__init__ Popen kwargs check (no temp directory or disk writes).
        popen_kwargs: dict[str, Any] = {}

        class InitFakeProc:
            def __init__(self):
                self.stdin = io.StringIO()
                self.stdout = io.StringIO("OK\n")

            def wait(self, timeout=None):
                return 0

            def kill(self):
                pass

        def capture_popen(*_args, **kwargs):
            popen_kwargs.update(kwargs)
            return InitFakeProc()

        fake_bin = Path(sys.executable)
        with (
            patch.object(bfdb, "_resolve_executable", return_value=fake_bin),
            patch.object(bfdb.subprocess, "Popen", side_effect=capture_popen),
        ):
            inst = bfdb.RapfiAnalyst(fake_bin, fake_bin.parent)
            inst.close()
        self.assertEqual(popen_kwargs.get("encoding"), "utf-8")
        self.assertEqual(popen_kwargs.get("errors"), "replace")

    def test_uho_eval_passes_and_assemble_invariants(self):
        self.assertTrue(bub.uho_eval_passes([80, 95], 60, 140, 50))
        self.assertTrue(bub.uho_eval_passes([-110, -70], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([59, 80], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([80, 141], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([65, -65], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([65, 120], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([30000, 30000], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([True, 80], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes([80, None], 60, 140, 50))
        self.assertFalse(bub.uho_eval_passes(None, 60, 140, 50))

        # Assemble exact 50/50 Black/White sign balance, disjoint splits, and forbidden-key exclusion.
        cands = []
        idx = 0
        for sign in (1, -1):
            for x in range(1, 14):
                for y in range(1, 14):
                    if (x, y) in ((7, 7), (7, 6)):
                        continue
                    moves = [(7, 7), (7, 6), (x, y)]
                    cands.append({
                        "moves": moves,
                        "category": "uho_natural",
                        "source": f"syn#{idx}",
                        "eval": [sign * 85, sign * 90],
                    })
                    idx += 1
                    if idx >= 40 and sign == 1:
                        break
                if idx >= 40 and sign == 1:
                    break
        forbidden = {bb.canonical(cands[0]["moves"])}
        books = bub.assemble_uho(cands, {"stc": 8, "ltc": 4}, seed=42, forbidden=forbidden)
        self.assertEqual(len(books["stc"]), 8)
        self.assertEqual(len(books["ltc"]), 4)
        stc_keys = {bb.canonical(c["moves"]) for c in books["stc"]}
        ltc_keys = {bb.canonical(c["moves"]) for c in books["ltc"]}
        self.assertFalse(stc_keys & ltc_keys)
        self.assertFalse((stc_keys | ltc_keys) & forbidden)
        for name in ("stc", "ltc"):
            ev2 = [c["eval"][1] for c in books[name]]
            self.assertEqual(sum(1 for v in ev2 if v > 0), len(ev2) // 2)
            self.assertEqual(sum(1 for v in ev2 if v < 0), len(ev2) // 2)

        # Exact 2:1 proportional stratification across 3 ply bands (no round-robin aliasing, Astra R1 P2-01).
        strat_cands = []
        seen_strat_keys: set[tuple] = set()
        s_idx = 0
        # Build distinct D4-unique legal 3-ply (short), 6-ply (mid), and 9-ply (deep) openings per sign.
        bases_by_sign = {
            1: (
                ("short", [(7, 7), (7, 6)]),
                ("mid", [(7, 7), (7, 6), (8, 7), (8, 6), (6, 8)]),
                ("deep", [(7, 7), (7, 6), (8, 7), (8, 6), (6, 8), (6, 7), (9, 8), (9, 7)]),
            ),
            -1: (
                ("short", [(7, 7), (8, 6)]),
                ("mid", [(7, 7), (8, 6), (6, 7), (8, 8), (5, 7)]),
                ("deep", [(7, 7), (8, 6), (6, 7), (8, 8), (5, 7), (9, 5), (5, 8), (10, 6)]),
            ),
        }
        for sign in (1, -1):
            for band_name, base in bases_by_sign[sign]:
                taken = 0
                used_base = set(base)
                for x in range(15):
                    for y in range(15):
                        if (x, y) in used_base:
                            continue
                        mv = base + [(x, y)]
                        key = bb.canonical(mv)
                        if key in seen_strat_keys or not bb.valid(mv, rule="freestyle"):
                            continue
                        seen_strat_keys.add(key)
                        strat_cands.append({
                            "moves": mv,
                            "category": "uho_natural",
                            "source": f"strat-{band_name}#{s_idx}",
                            "eval": [sign * 90, sign * 95],
                        })
                        s_idx += 1
                        taken += 1
                        if taken == 30:
                            break
                    if taken == 30:
                        break
                self.assertEqual(taken, 30)
        strat_books = bub.assemble_uho(strat_cands, {"stc": 120, "ltc": 60}, seed=101, forbidden=set())
        for bname, exp_per_band in (("stc", 40), ("ltc", 20)):
            counts = {b: sum(bb._ply_band(c["moves"]) == b for c in strat_books[bname]) for b in ("short", "mid", "deep")}
            self.assertEqual(counts, {"short": exp_per_band, "mid": exp_per_band, "deep": exp_per_band}, bname)

        # Historical STC/LTC membership lock: changing seed, expanding, or single-split rebuild
        # must NEVER migrate openings between STC and LTC (Astra R1 P1-01).
        orig_stc_keys = {bb.canonical(c["moves"]) for c in strat_books["stc"]}
        orig_ltc_keys = {bb.canonical(c["moves"]) for c in strat_books["ltc"]}
        preserved = {"stc": list(strat_books["stc"]), "ltc": list(strat_books["ltc"])}
        locked = {"stc": set(orig_stc_keys), "ltc": set(orig_ltc_keys)}
        rebuilt = bub.assemble_uho(
            strat_cands, {"stc": 120, "ltc": 60}, seed=102, forbidden=set(), preserved=preserved, locked_keys=locked
        )
        new_stc_keys = {bb.canonical(c["moves"]) for c in rebuilt["stc"]}
        new_ltc_keys = {bb.canonical(c["moves"]) for c in rebuilt["ltc"]}
        self.assertEqual(new_stc_keys, orig_stc_keys)
        self.assertEqual(new_ltc_keys, orig_ltc_keys)
        self.assertFalse(orig_stc_keys & new_ltc_keys)
        self.assertFalse(orig_ltc_keys & new_stc_keys)

        # Single-split rebuild (--ltc 0): LTC keys in forbidden cannot enter STC.
        stc_only = bub.assemble_uho(
            strat_cands, {"stc": 120, "ltc": 0}, seed=103, forbidden=set(orig_ltc_keys),
            preserved={"stc": list(strat_books["stc"]), "ltc": []}, locked_keys={"stc": set(orig_stc_keys), "ltc": set()},
        )
        self.assertEqual({bb.canonical(c["moves"]) for c in stc_only["stc"]}, orig_stc_keys)
        self.assertFalse({bb.canonical(c["moves"]) for c in stc_only["stc"]} & orig_ltc_keys)

        # Verifier identity mutation guard before checkpoint publish (Astra R1 P2-02).
        v_orig = {"executable_sha256": "a" * 64, "config_sha256": "b" * 64, "model_sha256": ["c" * 64]}
        v_mut = {"executable_sha256": "d" * 64, "config_sha256": "b" * 64, "model_sha256": ["c" * 64]}
        with patch.object(bub.bb, "verifier_identity", return_value=v_orig):
            bub._assert_verifier_unchanged(Path("rapfi"), Path("."), v_orig)
        with patch.object(bub.bb, "verifier_identity", return_value=v_mut):
            with self.assertRaises(RuntimeError):
                bub._assert_verifier_unchanged(Path("rapfi"), Path("."), v_orig)

        # load_all_existing_book_keys scans both official repo dir and custom out_dir (Astra R1 P1-01).
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            keys_loaded = bub.load_all_existing_book_keys([mt.OPENINGS_DIR, tdir], set())
            self.assertGreaterEqual(len(keys_loaded), 12000)

    def test_frozen_uho_opening_books_valid_and_d4_disjoint(self):
        uho_specs = [
            ("uho_freestyle_stc", "stc", mt.DEFAULT_UHO_STC_OPENINGS, "freestyle", 2048, 60, 140, 50),
            ("uho_freestyle_ltc", "ltc", mt.DEFAULT_UHO_LTC_OPENINGS, "freestyle", 1024, 60, 140, 50),
            ("uho_renju_stc", "stc", mt.DEFAULT_UHO_RENJU_STC_OPENINGS, "renju", 2048, 50, 125, 50),
            ("uho_renju_ltc", "ltc", mt.DEFAULT_UHO_RENJU_LTC_OPENINGS, "renju", 1024, 50, 125, 50),
        ]
        sha256_re = re.compile(r"^[0-9a-f]{64}$")

        # Verify book_style routing and unsupported standard UHO error.
        with self.assertRaises(FileNotFoundError):
            mt.default_openings_for_rule("stc", "standard", book_style="uho")
        with self.assertRaises(ValueError):
            mt.normalize_book_style("unknown")

        keys_by_book: dict[str, set] = {}
        # Load all 6 frozen balanced books to verify strict cross-style D4 disjointness.
        for path in (
            mt.DEFAULT_STC_OPENINGS,
            mt.DEFAULT_LTC_OPENINGS,
            mt.DEFAULT_STANDARD_STC_OPENINGS,
            mt.DEFAULT_STANDARD_LTC_OPENINGS,
            mt.DEFAULT_RENJU_STC_OPENINGS,
            mt.DEFAULT_RENJU_LTC_OPENINGS,
        ):
            bdata = json.loads(path.read_text(encoding="utf-8"))
            keys_by_book[path.name] = {
                d4_canonical([tuple(map(int, m.split(","))) for m in item["moves"]])
                for item in bdata["openings"]
            }

        for label, preset_name, path, rule, expected_count, min_cp, max_cp, drift in uho_specs:
            self.assertTrue(path.is_file(), f"Missing frozen UHO opening book: {path}")
            self.assertEqual(mt.default_openings_for_rule(preset_name, rule, book_style="uho"), path, label)
            self.assertEqual(
                mt.resolve_gate_book_style({"openings_sha256": mt.sha256_file(path)}, preset_name, rule),
                "uho",
                label,
            )
            self.assertEqual(
                mt.resolve_gate_book_style(
                    {"openings_sha256": mt.sha256_file(mt.default_openings_for_rule(preset_name, rule))},
                    preset_name,
                    rule,
                ),
                "balanced",
                label,
            )
            book = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(book.get("schema"), "momoku-opening-book-v2", label)
            self.assertEqual(book.get("board_size"), 15, label)
            self.assertEqual(book.get("coordinate_system"), "gomocup-zero-based", label)
            self.assertEqual(book.get("rule"), rule, label)
            self.assertEqual(book["count"], expected_count, label)
            self.assertEqual(book["count"], len(book["openings"]), label)
            self.assertEqual(
                dict(Counter(item["category"] for item in book["openings"])),
                book.get("composition"),
                label,
            )
            ver = book.get("verification", {})
            self.assertEqual(ver.get("book_style"), "uho", label)
            self.assertEqual(ver.get("nodes"), [1_000_000, 4_000_000], label)
            self.assertEqual(ver.get("min_cp"), min_cp, label)
            self.assertEqual(ver.get("max_cp"), max_cp, label)
            self.assertEqual(ver.get("drift"), drift, label)
            self.assertEqual(ver.get("rapfi_eval_perspective"), "black", label)
            self.assertEqual(ver.get("rule"), rule, label)
            verifier = ver.get("verifier") or {}
            self.assertRegex(str(verifier.get("executable_sha256", "")), sha256_re, label)
            self.assertRegex(str(verifier.get("config_sha256", "")), sha256_re, label)
            models = verifier.get("model_sha256")
            self.assertIsInstance(models, list, label)
            self.assertGreater(len(models), 0, label)
            for mhash in models:
                self.assertRegex(str(mhash), sha256_re, label)

            loaded = mt.load_match_openings(path, None, rule=rule, require_explicit_non_freestyle=True)
            self.assertEqual(len(loaded), expected_count, label)

            keys: set = set()
            ids: set[str] = set()
            pos_n = 0
            neg_n = 0
            for item in book["openings"]:
                self.assertNotIn(item["id"], ids, label)
                ids.add(item["id"])
                coords = [tuple(map(int, m.split(","))) for m in item["moves"]]
                self.assertTrue(bb.valid(coords, rule=rule), f"Invalid/terminal UHO {rule} opening: {item['id']}")
                ev = item["rapfi_eval"]
                self.assertTrue(
                    bub.uho_eval_passes(ev, min_cp, max_cp, drift),
                    f"UHO eval out of band for {label}/{item['id']}: {ev}",
                )
                if ev[1] > 0:
                    pos_n += 1
                else:
                    neg_n += 1
                key = d4_canonical(coords)
                self.assertNotIn(key, keys, f"Duplicate D4 opening in {label}: {item['id']}")
                keys.add(key)
            self.assertEqual(pos_n, expected_count // 2, f"{label}: must be 50/50 Black/White balanced")
            self.assertEqual(neg_n, expected_count // 2, f"{label}: must be 50/50 Black/White balanced")
            keys_by_book[label] = keys

        # Verify STC and LTC UHO books have matching ply-band distributions (within 2.0pp, Astra R1 P2-01).
        for rule_name, stc_p, ltc_p in (
            ("freestyle", mt.DEFAULT_UHO_STC_OPENINGS, mt.DEFAULT_UHO_LTC_OPENINGS),
            ("renju", mt.DEFAULT_UHO_RENJU_STC_OPENINGS, mt.DEFAULT_UHO_RENJU_LTC_OPENINGS),
        ):
            stc_ops = json.loads(stc_p.read_text(encoding="utf-8"))["openings"]
            ltc_ops = json.loads(ltc_p.read_text(encoding="utf-8"))["openings"]
            for band in ("short", "mid", "deep"):
                stc_pct = 100.0 * sum(
                    bb._ply_band([tuple(map(int, m.split(","))) for m in it["moves"]]) == band for it in stc_ops
                ) / len(stc_ops)
                ltc_pct = 100.0 * sum(
                    bb._ply_band([tuple(map(int, m.split(","))) for m in it["moves"]]) == band for it in ltc_ops
                ) / len(ltc_ops)
                self.assertLessEqual(
                    abs(stc_pct - ltc_pct),
                    2.0,
                    f"{rule_name} UHO {band} ply band mismatch: STC={stc_pct:.1f}% vs LTC={ltc_pct:.1f}%",
                )

        # Every UHO book must be pairwise D4-disjoint from every other UHO and balanced book.
        uho_labels = [spec[0] for spec in uho_specs]
        all_labels = list(keys_by_book.keys())
        for u_lbl in uho_labels:
            for other in all_labels:
                if other == u_lbl:
                    continue
                overlap = keys_by_book[u_lbl] & keys_by_book[other]
                self.assertFalse(
                    overlap,
                    f"UHO book {u_lbl} overlaps with {other} on {len(overlap)} D4-equivalent openings!",
                )

    def test_nodestime_parsing_clock_accounting_audit_and_pr_guard(self):
        # 1. parse_nodestime & reject_nodestime_in_opts contracts.
        self.assertEqual(mt.parse_nodestime(None), 0)
        self.assertEqual(mt.parse_nodestime("0"), 0)
        self.assertEqual(mt.parse_nodestime("off"), 0)
        self.assertEqual(mt.parse_nodestime("auto", use_nnue=True), mt.REFERENCE_NPS["nnue"] // 1000)
        self.assertEqual(mt.parse_nodestime("auto", use_nnue=False), mt.REFERENCE_NPS["classical"] // 1000)
        self.assertEqual(mt.parse_nodestime("450"), 450)
        self.assertEqual(mt.parse_nodestime(10000), 10000)
        for bad in (True, -1, 10001, "10001", "abc", 1.5):
            with self.assertRaises(ValueError):
                mt.parse_nodestime(bad)
        with self.assertRaises(ValueError):
            mt.reject_nodestime_in_opts({"NodesTime": 450}, "test")

        # 2. play_single_game deducts nodes / nodestime (ignoring wall time), logs virtual_ms, and detects virtual forfeits.
        configured_opts: list[dict] = []
        black_moves = iter(["0,0", "1,0", "2,0", "3,0", "4,0"])
        white_moves = iter(["0,14", "1,14", "2,14", "3,14"])

        class FakeNodesTimeEngine:
            idx = 0

            def __init__(self, _binary, timeout=30.0):
                self.side = "black" if FakeNodesTimeEngine.idx % 2 == 0 else "white"
                FakeNodesTimeEngine.idx += 1
                self.received_at = 0.0
                self._next_nodes = 1000

            def configure(self, opts):
                configured_opts.append(dict(opts))

            def send(self, cmd):
                self._last_cmd = cmd

            def wait(self, prefix):
                if prefix == "readyok":
                    return ["readyok"]
                self.received_at = mt.time.monotonic()
                mv = next(black_moves if self.side == "black" else white_moves)
                return [
                    f"info depth 6 seldepth 8 score cp 10 nodes {self._next_nodes} nps 50000 time 20 pv {mv}",
                    f"info nodes {self._next_nodes}",
                    f"bestmove {mv}",
                ]

            def close(self):
                pass

        with patch.object(mt, "UciEngine", FakeNodesTimeEngine):
            game = mt.play_single_game(
                [(7, 7), (7, 8)],
                Path("dummy_b"),
                Path("dummy_w"),
                {"Threads": 1, "Hash": 16},
                {"Threads": 1, "Hash": 16},
                "clock",
                0,
                0,
                300.0,
                tc_ms=(1000.0, 50.0),
                draw_adj=None,
                win_adj=None,
                nodestime=500,
            )
        self.assertEqual(game["winner"], "black")
        self.assertEqual(game["end"], "five")
        self.assertEqual(configured_opts[0]["nodestime"], 500)
        self.assertEqual(configured_opts[1]["nodestime"], 500)
        # First move spends 1000 / 500 = 2.0 virtual ms -> remaining 1000 - 2 + 50 = 1048.0 virtual ms.
        self.assertAlmostEqual(game["search"][0]["virtual_ms"], 2.0, places=4)
        self.assertAlmostEqual(game["search"][0]["clock"], 1048.0, places=4)

        # Virtual forfeit when nodes / nodestime exceeds remaining virtual clock.
        class ForfeitNodesTimeEngine(FakeNodesTimeEngine):
            def wait(self, prefix):
                if prefix == "readyok":
                    return ["readyok"]
                self.received_at = mt.time.monotonic()
                return ["info nodes 600000", "bestmove 0,0"]

        with patch.object(mt, "UciEngine", ForfeitNodesTimeEngine):
            ff_game = mt.play_single_game(
                [(7, 7), (7, 8)],
                Path("dummy_b"),
                Path("dummy_w"),
                {"Threads": 1, "Hash": 16},
                {"Threads": 1, "Hash": 16},
                "clock",
                0,
                0,
                300.0,
                tc_ms=(1000.0, 50.0),
                draw_adj=None,
                win_adj=None,
                nodestime=500,
            )
        self.assertEqual(ff_game["end"], "time_forfeit")
        self.assertEqual(ff_game["winner"], "white")
        self.assertEqual(ff_game["forfeit"]["nodes"], 600000)
        self.assertAlmostEqual(ff_game["forfeit"]["ms"], 1200.0, places=4)

        # 3. audit_match_dir replays nodestime clocks from nodes / nodestime (decoupled from wall-clock ms).
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td)
            book_p = out_dir / "book.json"
            book_p.write_text(
                json.dumps({"schema": "momoku-opening-book-v1", "openings": [{"id": "op-0", "moves": ["7,7", "7,8"]}]}),
                encoding="utf-8",
            )
            fake_bin = out_dir / "eng"
            fake_bin.write_bytes(b"fake-eng")
            bin_sha = mt.sha256_file(fake_bin)
            book_sha = mt.sha256_file(book_p)
            # Deliberately set huge wall-clock ms (99999.0) that would flag under wall-clock,
            # while nodes=1000 / nodestime=500 = 2.0 virtual ms matches logged clock!
            for entry in game["search"]:
                entry["ms"] = 99999.0
            pair = {
                "pair_idx": 0,
                "seq": 1,
                "opening_id": "op-0",
                "opening_moves": ["7,7", "7,8"],
                "pair_bin": 2,
                "cand_wins": 1,
                "draws": 0,
                "cand_losses": 1,
                "game_cand_black": game,
                "game_cand_white": game,
            }
            sprt = mt.dataclasses.asdict(mt.compute_pentanomial_sprt([0, 0, 1, 0, 0], 1, 0, 1, 0.0, 4.0, 0.05, 0.05))
            sprt["status"] = "INCONCLUSIVE"
            meta = {
                "schema": "momoku-sprt-match-v3",
                "preset": "stc",
                "rule": "freestyle",
                "mode": "clock",
                "nodestime": 500,
                "tc": "1+0.05",
                "tc_ms": [1000.0, 50.0],
                "tc_scale": 1.0,
                "reference_nps": 500000,
                "nps_probe": None,
                "draw_adjudication": None,
                "win_adjudication": None,
                "hash_mb": 16,
                "elo0": 0.0,
                "elo1": 4.0,
                "alpha": 0.05,
                "beta": 0.05,
                "seed": 42,
                "min_pairs": 1,
                "planned_pairs": 1,
                "workers": 1,
                "base": str(fake_bin),
                "base_sha256": bin_sha,
                "cand": str(fake_bin),
                "cand_sha256": bin_sha,
                "openings": str(book_p),
                "openings_sha256": book_sha,
                "base_options": {"Threads": 1, "Hash": 16},
                "cand_options": {"Threads": 1, "Hash": 16},
                "time_forfeits": 0,
                "run_errors": [],
                "sprt": sprt,
            }
            games_path = out_dir / "games.jsonl"
            games_path.write_text(json.dumps(pair) + "\n", encoding="utf-8")
            (out_dir / "match_meta.json").write_text(json.dumps(meta), encoding="utf-8")
            report_meta = {**meta, "games_sha256": mt.sha256_file(games_path)}
            (out_dir / "report.json").write_text(json.dumps(report_meta), encoding="utf-8")

            audit = mt.audit_match_dir(out_dir)
            self.assertEqual(audit["status"], "PASS", audit)
            chk_map = {c["name"]: c for c in audit["checks"]}
            self.assertEqual(chk_map["search_budget"]["status"], "pass")
            self.assertIn("nodestime=500", chk_map["search_budget"]["detail"])

            # 4. gate_configuration MUST reject nodestime reports as official wall-clock PR gates!
            gate_errs = mt.gate_configuration(meta, "stc", book_p)
            self.assertTrue(any("nodestime" in e.lower() for e in gate_errs), gate_errs)

            # 5. cmd_spsa with --group time --nodestime auto enables clock-scoped params and passes nodestime.
            spsa_out = out_dir / "spsa_out"
            fake_params = [
                {
                    "name": "TimeMovesToGo",
                    "default": 28,
                    "min": 10,
                    "max": 60,
                    "step": 4,
                    "category": "time",
                    "group": "time",
                    "scope": "clock",
                    "value": 28,
                }
            ]
            seen_spsa_calls: list[tuple] = []

            def fake_play_pair(*pargs, **pkwargs):
                seen_spsa_calls.append((pargs, pkwargs))
                return pair

            spsa_args = mt.build_parser().parse_args(
                [
                    "spsa",
                    "--engine",
                    str(fake_bin),
                    "--no-nnue",
                    "--openings",
                    str(book_p),
                    "--group",
                    "time",
                    "--nodestime",
                    "auto",
                    "--iterations",
                    "1",
                    "--pairs-per-iter",
                    "1",
                    "--workers",
                    "1",
                    "--output",
                    str(spsa_out),
                ]
            )
            with (
                patch.object(mt, "query_tuneparams", return_value=fake_params),
                patch.object(mt, "probe_clock_support"),
                patch.object(mt, "probe_nodestime_support"),
                patch.object(mt, "play_opening_pair", side_effect=fake_play_pair),
            ):
                rc = mt.cmd_spsa(spsa_args)
            self.assertEqual(rc, 0)
            self.assertEqual(len(seen_spsa_calls), 1)
            call_args, call_kwargs = seen_spsa_calls[0]
            self.assertEqual(call_args[6], "clock")
            self.assertEqual(call_args[10], (20000.0, 200.0))
            self.assertEqual(call_kwargs["nodestime"], mt.REFERENCE_NPS["classical"] // 1000)
            summary = json.loads((spsa_out / "best_params.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["mode"], "clock")
            self.assertEqual(summary["nodestime"], mt.REFERENCE_NPS["classical"] // 1000)
            self.assertNotIn("--nodestime", summary["validate_ltc_command"])

            # 6. [Astra R1 P1-02] Local clock SPSA MUST abort with non-zero exit code and write NO best_params.json
            #    when any game suffers a time forfeit (zero-fault policy).
            ff_out = out_dir / "spsa_forfeit_abort"
            ff_pair = {
                "pair_idx": 0,
                "opening_id": "op-0",
                "opening_moves": ["7,7", "7,8"],
                "pair_bin": 4,
                "cand_wins": 2,
                "draws": 0,
                "cand_losses": 0,
                "game_cand_black": ff_game,
                "game_cand_white": ff_game,
            }
            ff_args = mt.build_parser().parse_args(
                [
                    "spsa",
                    "--engine",
                    str(fake_bin),
                    "--no-nnue",
                    "--openings",
                    str(book_p),
                    "--group",
                    "time",
                    "--mode",
                    "clock",
                    "--tc",
                    "10+0.1",
                    "--no-tc-scaling",
                    "--iterations",
                    "2",
                    "--pairs-per-iter",
                    "1",
                    "--workers",
                    "1",
                    "--output",
                    str(ff_out),
                ]
            )
            with (
                patch.object(mt, "query_tuneparams", return_value=fake_params),
                patch.object(mt, "probe_clock_support"),
                patch.object(mt, "play_opening_pair", return_value=ff_pair),
            ):
                ff_rc = mt.cmd_spsa(ff_args)
            self.assertEqual(ff_rc, 1)
            self.assertFalse((ff_out / "best_params.json").exists())
            hist_lines = [json.loads(ln) for ln in (ff_out / "spsa_history.jsonl").read_text(encoding="utf-8").splitlines() if ln.strip()]
            self.assertEqual(len(hist_lines), 1)
            self.assertEqual(hist_lines[0]["status"], "aborted_time_forfeit")

    def test_uci_engine_reaps_exit_code_on_eof_and_broken_pipe(self) -> None:
        """UciEngine.wait() and send() reap exit status when pipe EOF/BrokenPipe races ahead of poll()."""
        import queue as _queue

        class DelayedReapProc:
            def __init__(self, exit_code: int | None, timeout_wait: bool = False, fail_stdin: bool = False) -> None:
                self._exit_code = exit_code
                self._timeout_wait = timeout_wait
                self.returncode: int | None = None
                self.wait_calls = 0
                self.stdin = self if fail_stdin else io.StringIO()

            def poll(self) -> int | None:
                return self.returncode

            def wait(self, timeout: float | None = None) -> int:
                self.wait_calls += 1
                if self._timeout_wait:
                    raise mt.subprocess.TimeoutExpired(cmd=["momoku"], timeout=timeout or 1.0)
                self.returncode = self._exit_code
                assert self.returncode is not None
                return self.returncode

            def write(self, _data: str) -> int:
                raise BrokenPipeError("child terminated mid-write")

            def flush(self) -> None:
                pass

        # 1. wait() EOF race: poll() initially returns None, wait(timeout=1.0) reaps -15 (never reports 'code None').
        eng_eof = mt.UciEngine.__new__(mt.UciEngine)
        eng_eof.timeout = 5.0
        eng_eof.proc = DelayedReapProc(exit_code=-15)
        eng_eof._lines = _queue.Queue()
        eng_eof._lines.put((None, 0.0))
        eng_eof._stderr_lines = []
        with self.assertRaises(RuntimeError) as eof_ctx:
            eng_eof.wait("bestmove ")
        self.assertIn("engine terminated with code -15:", str(eof_ctx.exception))
        self.assertEqual(eng_eof.proc.wait_calls, 1)

        # 2. wait() timeout while reaping (child closed stdout without exiting) still surfaces code None.
        eng_hang = mt.UciEngine.__new__(mt.UciEngine)
        eng_hang.timeout = 5.0
        eng_hang.proc = DelayedReapProc(exit_code=None, timeout_wait=True)
        eng_hang._lines = _queue.Queue()
        eng_hang._lines.put((None, 0.0))
        eng_hang._stderr_lines = ["hung"]
        with self.assertRaises(RuntimeError) as hang_ctx:
            eng_hang.wait("readyok")
        self.assertIn("engine terminated with code None:", str(hang_ctx.exception))
        self.assertEqual(eng_hang.proc.wait_calls, 1)

        # 3. send() BrokenPipeError race: reaps -15 and raises RuntimeError('engine exited unexpectedly (-15): ...').
        eng_pipe_term = mt.UciEngine.__new__(mt.UciEngine)
        eng_pipe_term.proc = DelayedReapProc(exit_code=-15, fail_stdin=True)
        eng_pipe_term._stderr_lines = []
        with self.assertRaises(RuntimeError) as pipe_ctx:
            eng_pipe_term.send("isready")
        self.assertIn("engine exited unexpectedly (-15):", str(pipe_ctx.exception))
        self.assertIsInstance(pipe_ctx.exception.__cause__, BrokenPipeError)

        # 4. send() BrokenPipeError on real crash (-11) reaps and surfaces -11 (never hides crashes).
        eng_pipe_crash = mt.UciEngine.__new__(mt.UciEngine)
        eng_pipe_crash.proc = DelayedReapProc(exit_code=-11, fail_stdin=True)
        eng_pipe_crash._stderr_lines = ["segfault"]
        with self.assertRaises(RuntimeError) as crash_ctx:
            eng_pipe_crash.send("go movetime 100")
        self.assertIn("engine exited unexpectedly (-11):", str(crash_ctx.exception))

        # 5. send() OSError when child did NOT exit preserves the original OSError.
        eng_pipe_alive = mt.UciEngine.__new__(mt.UciEngine)
        eng_pipe_alive.proc = DelayedReapProc(exit_code=None, timeout_wait=True, fail_stdin=True)
        eng_pipe_alive._stderr_lines = []
        with self.assertRaises(BrokenPipeError):
            eng_pipe_alive.send("isready")


if __name__ == "__main__":
    unittest.main()
