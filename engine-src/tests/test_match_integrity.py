# SPDX-License-Identifier: GPL-3.0-only
"""Regression tests for clock isolation, evidence binding and scheduled SPRT."""
import contextlib
import io
import json
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import momoku_tune as mt


def candidate_win(color):
    # Both games are legal and end at the first five. The opponent never has a four.
    moves = []
    for x in range(5):
        for side in ("black", "white"):
            moves.append(f"{x},0" if side == color else f"{2*x},14")
            if x == 4 and side == color:
                return {"end": "five", "winner": color, "opening_plies": 0, "plies": len(moves), "moves": moves,
                        "search": [{"ms": 1, "nodes": 1, "score": None, "bound": None, "pv": []} for _ in moves]}


def winning_pair(idx, opening, *unused):
    return {"pair_idx": idx, "opening_id": opening["id"], "opening_moves": [], "pair_bin": 4,
            "cand_wins": 2, "draws": 0, "cand_losses": 0,
            "game_cand_black": candidate_win("black"), "game_cand_white": candidate_win("white")}


class MatchIntegrityTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.book = self.root / "book.json"
        self.book.write_text(json.dumps({"openings": [{"id": str(i), "moves": []} for i in range(40)]}))
        self.parser = mt.build_parser()

    def match(self, name, worker, *extra):
        out = self.root / name
        args = self.parser.parse_args(["match", "--base", sys.executable, "--mode", "nodes", "--no-nnue",
                                       "--openings", str(self.book), "--output", str(out), "--workers", "4",
                                       "--min-pairs", "2", "--elo1", "200", *extra])
        with patch.object(mt, "play_opening_pair", side_effect=worker), contextlib.redirect_stdout(io.StringIO()):
            return mt.cmd_match(args), out

    def test_result_order_is_independent_of_finishing_order(self):
        later_finished = threading.Event()
        def slow_first(idx, opening, *args):
            if idx == 0:
                self.assertTrue(later_finished.wait(3))
            else:
                later_finished.set()
            return winning_pair(idx, opening)
        rc, parallel = self.match("parallel", slow_first)
        self.assertEqual(rc, 0)
        rc, serial = self.match("serial", winning_pair, "--workers", "1")
        self.assertEqual(rc, 0)
        a, b = [json.loads((p / "report.json").read_text()) for p in (parallel, serial)]
        self.assertEqual(a["sprt"], b["sprt"])
        self.assertEqual(a["sprt"]["status"], "H1_ACCEPTED")
        pairs = [json.loads(line) for line in (parallel / "games.jsonl").read_text().splitlines()]
        self.assertEqual([p["pair_idx"] for p in pairs], list(range(len(pairs))))
        with self.assertRaises(FileExistsError):
            self.match("parallel", winning_pair)
        pairs.reverse()
        (parallel / "games.jsonl").write_text("".join(json.dumps(p)+"\n" for p in pairs))
        failed = [c["name"] for c in mt.audit_match_dir(parallel)["checks"] if c["status"] == "fail"]
        self.assertIn("pair_completeness", failed)

    def test_short_cap_and_corrupt_or_partial_evidence_do_not_certify(self):
        rc, out = self.match("short", winning_pair, "--min-pairs", "20", "--max-pairs", "10")
        self.assertEqual(rc, 0)
        self.assertEqual(json.loads((out/"report.json").read_text())["sprt"]["status"], "INCONCLUSIVE")
        report = json.loads((out / "report.json").read_text())
        report["sprt"]["elo"] = float("nan")
        (out / "report.json").write_text(json.dumps(report))
        self.assertEqual(mt.audit_match_dir(out)["status"], "FAIL")
        (out / "report.json").unlink()
        args = self.parser.parse_args(["verify-games","--dir",str(out),"--no-write"])
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertNotEqual(mt.cmd_verify_games(args), 0)

    def test_worker_fault_retains_evidence_and_fails(self):
        def broken(idx, op, *args):
            if idx == 1:
                raise RuntimeError("engine exited")
            return winning_pair(idx, op)
        with contextlib.redirect_stderr(io.StringIO()):
            rc, out = self.match("fault", broken)
        self.assertNotEqual(rc, 0)
        report = json.loads((out/"report.json").read_text())
        self.assertEqual(report["sprt"]["status"], "INVALID")
        self.assertEqual(report["sprt"]["pairs"], 1)
        self.assertIn("pair 1", report["run_errors"][0])
        self.assertEqual(mt.audit_match_dir(out)["status"], "FAIL")

    def test_clock_forfeit_invalidates_even_without_output(self):
        def flagged(idx, opening, *args):
            pair = winning_pair(idx, opening)
            pair["game_cand_white"] = {
                "end": "time_forfeit", "winner": "white", "plies": 0, "opening_plies": 0,
                "moves": [], "search": [], "forfeit": {"side": "black", "ms": 1010, "clock_before": 1000},
            }
            # Supply genuine, clock-consistent telemetry on the other half of the pair.
            for step, info in enumerate(pair["game_cand_black"]["search"]):
                info["clock"] = 1000 - (step // 2 + 1)
            return pair

        options = ("--mode", "clock", "--tc", "1+0", "--no-tc-scaling", "--workers", "1")
        with patch.object(mt, "probe_clock_support"), contextlib.redirect_stderr(io.StringIO()):
            rc, out = self.match("flag", flagged, *options)
            self.assertNotEqual(rc, 0)
            report = json.loads((out / "report.json").read_text())
            self.assertEqual((report["time_forfeits"], report["sprt"]["pairs"], report["sprt"]["status"]), (1, 1, "INVALID"))
            checks = {c["name"]: c["status"] for c in mt.audit_match_dir(out)["checks"]}
            self.assertEqual(checks["time_forfeits"], "fail")
            self.assertEqual(checks["game_rejudge"], "pass")
            args = self.parser.parse_args(["match", "--base", sys.executable, "--no-nnue", "--openings", str(self.book), *options])
            with patch.object(mt, "play_opening_pair", side_effect=flagged), contextlib.redirect_stdout(io.StringIO()):
                self.assertNotEqual(mt.cmd_match(args), 0)

    def test_gate_checks_measured_clock_and_equal_resources(self):
        preset = mt.PRESETS["stc"]
        opts = {"Threads": 1, "Hash": 32}
        report = {**preset, "preset": "stc", "mode": "clock", "tc_ms": list(mt.parse_tc(preset["tc"])), "workers": 4, "hash_mb": 32,
                  "openings_sha256": mt.sha256_file(preset["openings"]), "base_options": opts, "cand_options": opts,
                  "reference_nps": mt.REFERENCE_NPS["classical"],
                  "nps_probe": {"median_nps": mt.REFERENCE_NPS["classical"], "concurrency": 4}}
        self.assertEqual(mt.gate_configuration(report, "stc", preset["openings"]), [])
        report.update(tc_ms=[1000, 10], cand_options={"Threads": 2, "Hash": 32})
        self.assertEqual(len(mt.gate_configuration(report, "stc", preset["openings"])), 2)

    def test_check_bench_binds_and_recomputes_samples(self):
        head, parent = "ab"*20, "cd"*20
        digest, base_digest = "c"*64, "b"*64
        vr = {"git_commit": head, "git_rev": head[:7], "engine_sha256": digest, "engine_bridge_sha256": None,
              "configuration": "Release", "build_settings": {"compiler": "gcc"}, "engine_isa": "disabled", "nnue_sha256": None}
        bv = dict(vr, git_commit=parent, git_rev=parent[:7], engine_sha256=base_digest)
        rows = [{"order": ["base", "cand"] if i % 2 == 0 else ["cand", "base"],
                 "base": {"nodes": 30, "signature": "0x10", "nps": 1000, "nnue_info": "no (disabled)"},
                 "cand": {"nodes": 30, "signature": "0x10", "nps": 1020, "nnue_info": "no (disabled)"}} for i in range(9)]
        ab = {"samples": rows, **mt.summarize_bench_pairs(rows), "base_sha256": base_digest, "base_bridge_sha256": None,
              "cand_sha256": digest, "cand_bridge_sha256": None, "nnue": None, "nnue_sha256": None}

        def check(report=ab, base=bv, cand=vr, comparison=None):
            return mt.check_bench_evidence(report, base, cand, parent, head, True, comparison)

        self.assertEqual(check(), [])
        # Legacy classical vs unloaded NNUE is valid, without relaxing the
        # per-side mode/ISA, weight, compiler or configuration evidence.
        unloaded = dict(vr, engine_isa="SSE", nnue_static_link=True)
        for row in rows:
            row["cand"]["nnue_info"] = "no (SSE4.1 native)"
        self.assertEqual(check(cand=unloaded), [])
        for info in ("yes (SSE4.1 native)", "no (AVX2/FMA native)"):
            rows[1]["cand"]["nnue_info"] = info
            self.assertTrue(check(cand=unloaded))
        rows[1]["cand"]["nnue_info"] = "no (SSE4.1 native)"
        for changed in (dict(unloaded, configuration="Debug"),
                        dict(unloaded, build_settings={"compiler": "clang"}),
                        dict(unloaded, nnue_sha256="a"*64)):
            self.assertTrue(check(cand=changed))
        self.assertTrue(check(cand=unloaded, comparison=["AVX2", "SSE"]))
        for row in rows:
            row["cand"]["nnue_info"] = "no (disabled)"
        for changed in ({}, dict(vr, git_commit="d"*40), dict(vr, engine_sha256="e"*64),
                        dict(vr, engine_bridge_sha256="f"*64), dict(vr, git_rev=head[:7]+"-dirty")):
            self.assertTrue(check(cand=changed))
        for changed in ({}, vr, dict(bv, configuration="Debug"), dict(bv, engine_sha256=digest),
                        dict(bv, engine_bridge_sha256=digest), dict(bv, build_settings={"compiler": "clang"})):
            self.assertTrue(check(base=changed))
        for changed in (dict(ab, samples=None), dict(ab, median_delta_pct=9), dict(ab, rounds=10),
                        dict(ab, base_nodes=29), dict(ab, cand_signature="0x20")):
            self.assertTrue(check(report=changed))
        rows[1]["base"]["signature"] = "0x11"
        self.assertTrue(check())
        rows[1]["base"]["signature"] = "0x10"
        for row in rows:
            row["cand"]["nps"] = 1010
        self.assertTrue(check(report={**ab, **mt.summarize_bench_pairs(rows)}))

        weight = "a"*64
        for record in (bv, vr):
            record.update(engine_isa="AVX512", engine_bridge_sha256=digest, nnue_sha256=weight)
        ab.update(base_bridge_sha256=digest, cand_bridge_sha256=digest)
        for row in rows:
            row["cand"]["nps"] = 1020
            for arm in ("base", "cand"):
                row[arm]["nnue_info"] = "no (AVX512 F/BW/DQ native (VNNI off))"
        self.assertTrue(check())  # NNUE verification, classical benchmark
        ab.update(nnue="network", nnue_sha256=weight)
        for row in rows:
            for arm in ("base", "cand"):
                row[arm]["nnue_info"] = "yes (AVX512 F/BW/DQ native (VNNI off))"
        self.assertEqual(check(), [])
        static_cand = dict(vr, nnue_static_link=True, engine_bridge_sha256=None)
        static_ab = dict(ab, cand_bridge_sha256=None)
        self.assertEqual(check(report=static_ab, cand=static_cand), [])
        self.assertTrue(check(report=static_ab, cand=dict(static_cand, nnue_static_link=False)))
        self.assertTrue(check(report=ab, cand=static_cand))
        for arm in ("base", "cand"):
            rows[1][arm]["nnue_info"] = "no (AVX512 F/BW/DQ native (VNNI off))"
            self.assertTrue(check())
            rows[1][arm]["nnue_info"] = rows[0][arm]["nnue_info"]
        self.assertTrue(check(base=dict(bv, nnue_sha256=None)))
        self.assertTrue(check(cand=dict(vr, nnue_sha256="d"*64)))
        for row in rows:
            row["cand"]["nnue_info"] = "yes (AVX512VNNI F/BW/DQ/VL native)"
        vr["engine_isa"] = "AVX512VNNI"
        self.assertTrue(check())
        self.assertTrue(check(comparison=["AVX2", "AVX512VNNI"]))
        self.assertEqual(check(comparison=["AVX512", "AVX512VNNI"]), [])
        self.assertTrue(check(base=dict(bv, configuration="Debug"), comparison=["AVX512", "AVX512VNNI"]))

        for isa in ("AVX2VNNI", "AVX2VNNIINT8"):
            vr["engine_isa"] = isa
            for row in rows:
                row["cand"]["nnue_info"] = f"yes ({isa} native)"
            self.assertTrue(check())  # An explicit ISA comparison is still required.
            self.assertEqual(check(comparison=["AVX512", isa]), [])
            self.assertTrue(check(comparison=["AVX512", "AVX512VNNI"]))

    def test_vnni_isa_comparison_cli(self):
        for isa in ("AVX2VNNI", "AVX2VNNIINT8"):
            args = mt.build_parser().parse_args(["pr-check", "--isa-comparison", "AVX2", isa])
            self.assertEqual(args.isa_comparison, ["AVX2", isa])

    def test_build_record_uses_full_configuring_cmake_version(self):
        preset = "debug"
        (self.root / "CMakePresets.json").write_text(json.dumps({
            "buildPresets": [{"name": "debug-build", "configuration": "Debug"}]}))
        build = self.root / "build" / "cmake" / preset
        build.mkdir(parents=True)
        cache = build / "CMakeCache.txt"
        # Model an upgraded build tree: both valid compiler files exist.
        # A vendor suffix must not be confused with the numerically identical upstream version.
        for version, compiler in [("3.31.6", "GNU"), ("3.31.6-custom", "Clang")]:
            info = build / "CMakeFiles" / version / "CMakeCXXCompiler.cmake"
            info.parent.mkdir(parents=True)
            info.write_text(f'set(CMAKE_CXX_COMPILER_ID "{compiler}")\nset(CMAKE_CXX_COMPILER_VERSION "1.2")\n')
        binary = self.root / "momoku"
        binary.touch()
        with patch.object(mt, "git_rev_short", return_value="unknown"):
            for version, expected in [("3.31.6-custom", "Clang"), ("3.31.6", "GNU")]:
                with self.subTest(version=version):
                    cache.write_text("CMAKE_CACHE_MAJOR_VERSION:INTERNAL=3\nCMAKE_CACHE_MINOR_VERSION:INTERNAL=31\n"
                                     "CMAKE_CACHE_PATCH_VERSION:INTERNAL=6\n"
                                     f"MOMOKU_VERIFY_CMAKE_VERSION:INTERNAL={version}\n")
                    record = mt.build_record(self.root, preset, binary, None)
                    self.assertEqual(record["build_settings"]["CMAKE_CXX_COMPILER_ID"], expected)

            # Default/debug presets now contain NNUE too. Record the actual
            # target configuration, including when an old OFF cache entry remains.
            header = cache.read_text()
            configurations = [
                ("", "disabled"),
                ("MOMOKU_RAPFI_NNUE:BOOL=ON\nMOMOKU_NNUE_ISA:STRING=AVX2\n", "AVX2"),
                ("MOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\nMOMOKU_NNUE_ISA:STRING=SSE\n", "SSE"),
                ("MOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\nMOMOKU_NNUE_ISA:STRING=native\n"
                 "MOMOKU_NNUE_RESOLVED_ISA:INTERNAL=AVX512VNNI\n", "AVX512VNNI"),
                ("MOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\nMOMOKU_NNUE_ISA:STRING=AVX2\n"
                 "MOMOKU_NNUE_RESOLVED_ISA:INTERNAL=AVX512VNNI\n", "AVX2"),
                ("MOMOKU_RAPFI_NNUE:BOOL=OFF\nMOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\n"
                 "MOMOKU_NNUE_ISA:STRING=SSE\n", "SSE"),
            ]
            for config, expected in configurations:
                with self.subTest(config=config):
                    cache.write_text(header + config)
                    record = mt.build_record(self.root, preset, binary, None)
                    self.assertEqual(record["engine_isa"], expected)

            for resolved in ("", "native", "disabled"):
                cache.write_text(header + "MOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\n"
                                 "MOMOKU_NNUE_ISA:STRING=native\n"
                                 f"MOMOKU_NNUE_RESOLVED_ISA:INTERNAL={resolved}\n")
                with self.assertRaisesRegex(ValueError, "no valid resolved ISA"):
                    mt.build_record(self.root, preset, binary, None)

    def test_verify_cross_checks_actual_engine_isa(self):
        for isa, token in mt.NNUE_ISA_NAMES.items():
            for enabled in (False, True):
                with self.subTest(isa=isa, enabled=enabled):
                    mt.verify_bench_identity({"engine_isa": isa},
                                             {"nnue_info": f"{'yes' if enabled else 'no'} ({token} native)"},
                                             enabled=enabled)
        for info in ("yes (AVX2VNNIINT8 native)", "yes (AVX2/FMA native)",
                     "no (AVX2VNNI native)", "", "yes (native)"):
            with self.assertRaisesRegex(ValueError, "differs from build record"):
                mt.verify_bench_identity({"engine_isa": "AVX2VNNI"}, {"nnue_info": info}, enabled=True)

        output = self.root / "verify.json"
        args = mt.build_parser().parse_args(["verify", "--worktree", str(self.root),
                                            "--preset", "linux-release", "--skip-format", "--output", str(output)])
        with contextlib.ExitStack() as stack:
            for name in ("find_cmake", "find_ctest", "run_build_tests", "run_protocol_smoke"):
                stack.enter_context(patch.object(mt, name))
            stack.enter_context(patch.object(mt, "find_default_nnue", return_value=None))
            stack.enter_context(patch.object(mt.subprocess, "run"))
            stack.enter_context(patch.object(mt, "build_configuration", return_value="Release"))
            stack.enter_context(patch.object(mt, "built_engine_path", return_value=self.root / "engine"))
            stack.enter_context(patch.object(mt, "build_record", return_value={"engine_isa": "AVX512VNNI"}))
            stack.enter_context(patch.object(mt, "run_builtin_bench_once",
                                            return_value={"nnue_info": "no (AVX2/FMA native (VNNI off))"}))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            with self.assertRaisesRegex(ValueError, "differs from build record"):
                mt.cmd_verify(args)
        self.assertFalse(output.exists(), "verify must not publish a passing mismatched report")

    def test_multi_config_tests_and_binary_follow_build_preset(self):
        preset = "debug"
        (self.root/"CMakePresets.json").write_text(json.dumps({"buildPresets": [
            {"name": "debug-build", "configuration": "Debug"}]}))
        build = self.root/"build"/"cmake"/preset
        build.mkdir(parents=True)
        for name in ("Debug", "Release"):
            binary = self.root/name
            binary.touch()
            (build/f"engine-path-{name}.txt").write_text(str(binary))
        configuration = mt.build_configuration(self.root, preset)
        self.assertEqual(mt.built_engine_path(self.root, preset), self.root/"Debug")
        with patch.object(mt.subprocess, "run") as run:
            mt.run_build_tests("ctest", self.root, preset, configuration)
            cmd = run.call_args.args[0]
            self.assertEqual(cmd[cmd.index("-C") + 1], "Debug")
        (self.root/"Debug").unlink()
        with self.assertRaises(FileNotFoundError):
            mt.built_engine_path(self.root, preset)

    def test_review_release_uses_actual_capabilities_for_smoke_and_bench(self):
        weight = self.root / "network.bin"
        weight.write_bytes(b"local test fixture")
        sha = "ab" * 20
        cases = [("SSE", "SSE", False, False), ("disabled", "disabled", False, False),
                 ("disabled", "SSE", False, False), ("disabled", "SSE", True, False),
                 ("disabled", "disabled", False, True)]
        for base_isa, cand_isa, classical, force_match in cases:
            with self.subTest(base=base_isa, cand=cand_isa, classical=classical, match=force_match):
                out = self.root / f"review-{base_isa}-{cand_isa}-{classical}-{force_match}"
                args = self.parser.parse_args(["review-pr", "--base-ref", sha, "--cand-ref", sha,
                                               "--preset", "linux-release",
                                               *([] if force_match else ["--nnue", str(weight)]),
                                               "--bench-rounds", "2", "--output", str(out),
                                               *(["--force-match", "--mode", "nodes", "--nodes", "100",
                                                  "--max-pairs", "1", "--min-pairs", "1", "--workers", "1"]
                                                 if force_match else []),
                                               *(["--no-nnue"] if classical else [])])

                def fake_build(tree, preset, jobs, run_tests, nnue):
                    isa = base_isa if tree.name == "base" else cand_isa
                    build = tree / "build" / "cmake" / preset
                    info = build / "CMakeFiles" / "3.31.6" / "CMakeCXXCompiler.cmake"
                    info.parent.mkdir(parents=True)
                    info.write_text('set(CMAKE_CXX_COMPILER_ID "GNU")\nset(CMAKE_CXX_COMPILER_VERSION "13.3")\n')
                    (tree / "CMakePresets.json").write_text(json.dumps({"buildPresets": [
                        {"name": f"{preset}-build", "configuration": "Release"}]}))
                    (build / "CMakeCache.txt").write_text(
                        "MOMOKU_VERIFY_CMAKE_VERSION:INTERNAL=3.31.6\n" +
                        ("MOMOKU_RAPFI_NNUE:BOOL=OFF\n" if isa == "disabled" else
                         "MOMOKU_NNUE_STATIC_LINK:INTERNAL=ON\nMOMOKU_NNUE_ISA:STRING=SSE\n"))
                    binary = tree / "engine"
                    binary.write_bytes(b"same engine fixture")
                    return binary

                def fake_bench(binary, **kwargs):
                    isa = base_isa if binary.parent.name == "base" else cand_isa
                    expected_weight = weight if isa != "disabled" and not classical else None
                    self.assertEqual(kwargs["nnue"], expected_weight)
                    mode = "yes" if expected_weight else "no"
                    return {"nodes": 100, "nps": 1000, "signature": "0x123", "time_ms": 100,
                            "nnue_info": f"{mode} ({'SSE4.1 native' if isa == 'SSE' else 'disabled'})"}

                with contextlib.ExitStack() as stack:
                    stack.enter_context(patch.object(mt, "_build_worktree", side_effect=fake_build))
                    smoke = stack.enter_context(patch.object(mt, "run_protocol_smoke"))
                    bench = stack.enter_context(patch.object(mt, "run_builtin_bench_once", side_effect=fake_bench))
                    stack.enter_context(patch.object(mt, "find_private_openings", return_value=None))
                    stack.enter_context(patch.dict(mt.os.environ, {"MOMOKU_NNUE_WEIGHT": str(weight)}))
                    stack.enter_context(patch.object(mt, "DEFAULT_LTC_OPENINGS", self.book))
                    stack.enter_context(patch.object(mt, "play_opening_pair", side_effect=winning_pair))
                    stack.enter_context(patch.object(mt, "git_rev_short", return_value=sha[:7]))
                    stack.enter_context(patch.object(mt.subprocess, "check_output",
                                                    side_effect=lambda cmd, **kw: "" if "diff" in cmd else sha))
                    stack.enter_context(patch.object(mt.subprocess, "run"))
                    stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
                    if base_isa != cand_isa and not classical:
                        with self.assertRaisesRegex(ValueError, "NNUE capability differs.*--no-nnue"):
                            mt.cmd_review_pr(args)
                        bench.assert_not_called()
                        smoke.assert_not_called()
                    else:
                        self.assertEqual(mt.cmd_review_pr(args), 0)
                        self.assertEqual(smoke.call_args.args[1],
                                         weight if cand_isa != "disabled" and not classical else None)
                        report = json.loads((out / "review.json").read_text())
                        self.assertNotIn("weights differ", report["reason"])
                        self.assertNotIn("ISA", report["reason"])
                        self.assertEqual(report["bench_ab"]["nnue_sha256"],
                                         mt.sha256_file(weight) if base_isa != "disabled" and not classical else None)
                        if force_match:
                            match = report["match"]
                            self.assertIsNone(match["nnue"])
                            self.assertIsNone(match["nnue_sha256"])
                            for side in ("base", "cand"):
                                self.assertNotIn("NNUEFile", match[f"{side}_options"])
                            self.assertEqual(match["sprt"]["pairs"], 1)
                            self.assertEqual(match["audit"]["status"], "PASS")

    def test_only_legacy_simplify_can_use_250ms(self):
        cfg = mt.PRESETS["simplify"]
        report = {**cfg, "preset": "simplify", "mode": "movetime", "tc": None, "base_supports_game_clock": False,
                  "openings_sha256": mt.sha256_file(cfg["openings"]), "base_options": {"Threads": 1, "Hash": 32},
                  "cand_options": {"Threads": 1, "Hash": 32}, "hash_mb": 32, "workers": 4}
        self.assertEqual(mt.gate_configuration(report, "simplify", cfg["openings"]), [])
        for change in ({"base_supports_game_clock": True}, {"movetime": 251}, {"elo1": 3}, {"tc": "60+0.6"}):
            self.assertTrue(mt.gate_configuration({**report, **change}, "simplify", cfg["openings"]))
        # Side-specific or case-variant NNUE overrides must fail calibration checks.
        for bad_opt in (
            {"NNUEBlackFile": "/tmp/renju_b.bin.lz4"},
            {"nnuewhitefile": "<internal>"},
            {"nnuefile": "/tmp/extra.bin.lz4"},
        ):
            bad_report = {**report, "cand_options": {**report["cand_options"], **bad_opt}}
            self.assertIn("NNUE differs from the calibrated network",
                          mt.gate_configuration(bad_report, "simplify", cfg["openings"]))
        # Non-freestyle Rule option must be rejected by freestyle gate calibration.
        std_rule_report = {**report, "cand_options": {**report["cand_options"], "Rule": "standard"}}
        self.assertTrue(
            any("does not match freestyle adjudicator" in e for e in mt.gate_configuration(std_rule_report, "simplify", cfg["openings"]))
        )
        # Audit must verify hashes of side-specific NNUE assets when present in match_meta.json.
        side_asset = self.root / "side_weight.bin.lz4"
        side_asset.write_bytes(b"side-weight-v1")
        audit_dir = self.root / "side_asset_audit"
        audit_dir.mkdir()
        meta = {
            "schema": "momoku-sprt-match-v3",
            "preset": "stc",
            "mode": "movetime",
            "movetime": 250,
            "elo0": 0,
            "elo1": 8,
            "alpha": 0.05,
            "beta": 0.05,
            "seed": 1,
            "min_pairs": 0,
            "planned_pairs": 1,
            "base": str(self.book),
            "base_sha256": mt.sha256_file(self.book),
            "cand": str(self.book),
            "cand_sha256": mt.sha256_file(self.book),
            "openings": str(self.book),
            "openings_sha256": mt.sha256_file(self.book),
            "cand_NNUEBlackFile": str(side_asset),
            "cand_NNUEBlackFile_sha256": mt.sha256_file(side_asset),
        }
        (audit_dir / "match_meta.json").write_text(json.dumps(meta))
        (audit_dir / "games.jsonl").write_text("")
        res_ok = mt.audit_match_dir(audit_dir)
        ok_check = next(c for c in res_ok["checks"] if c["name"] == "artifact_hashes")
        self.assertEqual(ok_check["status"], "pass")
        self.assertIn("cand_NNUEBlackFile", ok_check["detail"])
        side_asset.write_bytes(b"side-weight-tampered")
        res_bad = mt.audit_match_dir(audit_dir)
        bad_check = next(c for c in res_bad["checks"] if c["name"] == "artifact_hashes")
        self.assertEqual(bad_check["status"], "fail")
        self.assertIn("cand_NNUEBlackFile", bad_check["detail"])
        for preset in ("stc", "ltc"):
            self.assertTrue(mt.gate_configuration({**report, "preset": preset}, preset, cfg["openings"]))
        del report["base_supports_game_clock"]
        self.assertTrue(mt.gate_configuration(report, "simplify", cfg["openings"]))
        report["base_sha256"] = mt.sha256_file(self.book)
        with patch.object(mt, "supports_game_clock", return_value=False) as probe:
            self.assertEqual(mt.gate_configuration(report, "simplify", cfg["openings"], self.book), [])
            probe.assert_called_once()
            probe.reset_mock()
            report["base_sha256"] = "0"*64
            self.assertTrue(mt.gate_configuration(report, "simplify", cfg["openings"], self.book))
            probe.assert_not_called()

    def test_extra_bestmove_is_a_protocol_fault(self):
        eng = object.__new__(mt.UciEngine)
        eng.timeout = 1
        eng._lines = queue.Queue()
        eng._lines.put(("bestmove 0,0", 1.0))
        eng._lines.put(("readyok", 2.0))
        with self.assertRaisesRegex(RuntimeError, "unexpected bestmove"):
            eng.wait("readyok")

    def test_speed_gate_checks_every_round(self):
        args = self.parser.parse_args(["bench-ab", "--base", sys.executable, "--cand", sys.executable,
                                       "--rounds", "3", "--output", str(self.root/"ab.json")])
        results = [{"signature": s, "nodes": 50, "nps": 100} for s in "aabaaaaa"]
        with patch.object(mt, "run_builtin_bench_once", side_effect=results), contextlib.redirect_stdout(io.StringIO()):
            mt.cmd_bench_ab(args)
        self.assertFalse(json.loads((self.root/"ab.json").read_text())["non_functional_identical"])

    def test_held_out_spsa_and_missing_audit(self):
        args = self.parser.parse_args(["spsa", "--engine", sys.executable, "--openings", str(mt.DEFAULT_LTC_OPENINGS),
                                       "--output", str(self.root)])
        with self.assertRaisesRegex(ValueError, "overlaps"):
            mt.cmd_spsa(args)
        verdict, _ = mt.evaluate_review_verdict([], None, {"sprt": {"status": "H1_ACCEPTED", "elo": 99, "llr": 5}})
        self.assertEqual(verdict, "BLOCKED_AUDIT_FAIL")

    def test_opening_at_draw_cap_ends_before_first_search(self):
        moves = ["3,7", "7,2", "4,7", "6,3", "5,7", "8,4", "6,7", "10,5"]
        coords = [tuple(map(int, move.split(","))) for move in moves]
        adj = dict(mt.DEFAULT_DRAW_ADJUDICATION, min_ply=8, max_ply=8)
        with patch.object(mt, "UciEngine") as engine:
            game = mt.play_single_game(coords, self.root, self.root, {}, {}, "nodes", 32, 0, 1, draw_adj=adj)
            self.assertFalse(any(call.args[0].startswith("go ") for call in engine.return_value.send.call_args_list))
            with self.assertRaisesRegex(ValueError, "opening exceeds draw cap"):
                mt.play_single_game(coords + [(0, 0)], self.root, self.root, {}, {}, "nodes", 32, 0, 1, draw_adj=adj)
        self.assertEqual((game["end"], game["moves"], game["search"]), ("draw_adjudicated_ply", moves, []))
        self.assertEqual(mt.rejudge_game(game, moves, adj), (None, []))

        # The old runner allowed black to complete five one ply after the cap.
        late_win = dict(game, end="five", winner="black", plies=9, moves=moves + ["2,7"],
                        search=[{"score": 32000, "bound": None, "pv": ["2,7"]}])
        self.assertTrue(any("continued" in p for p in mt.rejudge_game(late_win, moves, adj)[1]))
        self.assertEqual(mt.rejudge_game(late_win, moves, dict(adj, max_ply=9)), ("black", []))

    def test_match_and_spsa_validate_entire_book_before_search(self):
        moves = ["7,7", "8,8", "6,6"]
        openings = [{"id": "short", "moves": moves[:1]}, {"id": "late", "moves": moves}]
        self.book.write_text(json.dumps({"openings": openings}))
        self.assertEqual(mt.load_match_openings(self.book, None), openings)
        self.assertEqual(mt.load_match_openings(self.book, dict(mt.DEFAULT_DRAW_ADJUDICATION, min_ply=1, max_ply=4)), openings)
        for limit in (2, 3):
            settings = ["--openings", str(self.book), "--no-nnue", "--draw-min-ply", "1", "--draw-max-ply", str(limit)]
            for command in (["match", "--base", sys.executable, "--max-pairs", "1"],
                            ["spsa", "--engine", sys.executable, "--output", str(self.root)]):
                with self.subTest(limit=limit, command=command[0]), patch.object(mt, "measure_concurrent_nps") as nps, \
                     patch.object(mt, "UciEngine") as engine:
                    args = self.parser.parse_args(command + settings)
                    with self.assertRaisesRegex(ValueError, f"opening late.*draw cap of {limit}"):
                        args.func(args)
                    nps.assert_not_called()
                    engine.assert_not_called()

    def test_match_audit_rejects_scored_draw_with_no_engine_moves(self):
        opening = {"id": "at-cap", "moves": ["7,7", "8,8"]}
        self.book.write_text(json.dumps({"openings": [opening]}))
        args = self.parser.parse_args(["match", "--base", sys.executable, "--mode", "nodes", "--no-nnue",
                                       "--openings", str(self.book), "--draw-min-ply", "1", "--draw-max-ply", "2",
                                       "--max-pairs", "1", "--output", str(self.root / "archived")])
        # Reproduce the old runner, which admitted this opening and logged two immediate draws.
        with patch.object(mt, "load_match_openings", return_value=[opening]), patch.object(mt, "UciEngine"), \
             contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_match(args), 1)
        audit = mt.audit_match_dir(self.root / "archived")
        self.assertEqual(audit["status"], "FAIL")
        detail = next(c["detail"] for c in audit["checks"] if c["name"] == "game_rejudge")
        for color in ("black", "white"):
            self.assertIn(f"pair 0 game_cand_{color}: scored draw without an engine move", detail)

    def test_pr_check_writes_report_for_invalid_draw_config(self):
        invalid = dict(mt.DEFAULT_DRAW_ADJUDICATION)
        del invalid["max_cp"]
        with patch.object(mt, "resolve_draw_adjudication", return_value=invalid):
            rc, out = self.match("broken-config", winning_pair, "--max-pairs", "1")
        self.assertEqual(rc, 1)
        output = self.root / "pr.md"
        args = self.parser.parse_args(["pr-check", "--base-ref", "HEAD", "--stc-report", str(out / "report.json"),
                                       "--output", str(output)])
        stderr = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
            self.assertEqual(mt.cmd_pr_check(args), 1)
        self.assertIn("draw_adjudication.max_cp", stderr.getvalue())
        markdown = output.read_text(encoding="utf-8")
        self.assertIn("invalid (draw_adjudication.max_cp", markdown)
        self.assertIn("invalid draw_adjudication config", markdown)
        self.assertIn("`FAIL`", markdown)

    def test_draw_audit_rejects_incomplete_or_malformed_scores(self):
        moves = ["0,0", "1,1"]
        cfg = dict(mt.DEFAULT_DRAW_ADJUDICATION, min_ply=2, consec_plies=2)
        exact = {"score": 0, "bound": None}
        search = [dict(exact, pv=[move]) for move in moves]
        game = dict(moves=moves, end="draw_adjudicated_score", winner=None, search=search)
        self.assertEqual(mt.rejudge_game(game, [], cfg), (None, []))
        for bad in ({"score": 0}, {"bound": None}, dict(search[1], score="0"), dict(search[1], score=False),
                    dict(search[1], bound="exact"), exact, dict(exact, pv=[]), dict(exact, pv=["2,2"])):
            with self.subTest(entry=bad):
                _, problems = mt.rejudge_game(dict(game, search=[search[0], bad]), [], cfg)
                self.assertTrue(any("ply 2:" in p for p in problems))

        def bad_pair(idx, opening, *unused):
            pair = winning_pair(idx, opening)
            del pair["game_cand_black"]["search"][0]["bound"]
            pair["game_cand_white"]["search"][0]["score"] = "0"
            return pair

        rc, out = self.match("bad-score", bad_pair, "--max-pairs", "2")
        self.assertNotEqual(rc, 0)
        audit = mt.audit_match_dir(out)
        self.assertEqual(audit["status"], "FAIL")
        detail = next(c["detail"] for c in audit["checks"] if c["name"] == "game_rejudge")
        for color in ("black", "white"):
            self.assertIn(f"pair 0 game_cand_{color}: ply 1:", detail)

    def test_replay_checks_draw_reason_when_moves_match(self):
        move = "7,7"
        recorded = dict(end="draw_adjudicated_score", winner=None, plies=1, opening_plies=0, moves=[move],
                        search=[dict(score=0, bound=None, pv=[move], nodes=1, ms=1)])

        def draw_pair(idx, opening, *unused):
            return dict(pair_idx=idx, opening_id=opening["id"], opening_moves=[], pair_bin=2,
                        cand_wins=0, draws=2, cand_losses=0, game_cand_black=recorded, game_cand_white=recorded)

        rc, out = self.match("replay-draw", draw_pair, "--max-pairs", "1", "--draw-min-ply", "1",
                             "--draw-max-ply", "1", "--draw-consec-plies", "1")
        self.assertEqual(rc, 0)
        for end, expected in (("draw_adjudicated_score", "PASS"), ("draw_adjudicated_ply", "FAIL")):
            with self.subTest(end=end), patch.object(mt, "play_single_game", return_value=dict(recorded, end=end)):
                audit = mt.audit_match_dir(out, replay=2)
                self.assertEqual(audit["status"], expected, audit["checks"])
                self.assertEqual(audit["games_replayed"], 2)
                if expected == "FAIL":
                    replay = next(c for c in audit["checks"] if c["name"] == "determinism_replay")
                    self.assertEqual(replay["status"], "fail")
                    self.assertIn("logged end 'draw_adjudicated_score', replayed 'draw_adjudicated_ply'", replay["detail"])

    def test_legacy_header_binds_draw_rules_for_rejudge_and_replay(self):
        dump = json.dump

        def write_old_header(meta, stream, **kwargs):
            header = dict(meta)
            header.pop("draw_adjudication", None)
            header.pop("win_adjudication", None)
            dump(header, stream, **kwargs)

        with patch.object(mt.json, "dump", side_effect=write_old_header):
            rc, out = self.match(
                "legacy-header", winning_pair, "--max-pairs", "1", "--no-draw-adjudication", "--no-win-adjudication"
            )
        self.assertEqual(rc, 0)
        meta, pairs, final = mt.load_match_dir(out)
        legacy = dict(meta)
        legacy.pop("draw_adjudication", None)
        legacy.pop("win_adjudication", None)
        changed = dict(meta, draw_adjudication=dict(mt.DEFAULT_DRAW_ADJUDICATION, min_ply=1, max_ply=1))
        for report, status in ((legacy, "PASS"), (meta, "PASS"), (changed, "FAIL")):
            with self.subTest(rule=report.get("draw_adjudication"), field_present="draw_adjudication" in report):
                with patch.object(mt, "load_match_dir", return_value=(report, pairs, final)), \
                     patch.object(mt, "_replay_one", side_effect=lambda game, *args: (game["moves"], game["end"])) as replay:
                    audit = mt.audit_match_dir(out, replay=2)
                self.assertEqual(audit["status"], status)
                checks = {c["name"]: c for c in audit["checks"]}
                self.assertEqual(checks["game_rejudge"]["status"], "pass")  # Both games legally continued past ply 1.
                self.assertEqual(replay.call_count, 2)
                self.assertTrue(all(call.args[-1] is None for call in replay.call_args_list))
                if status == "FAIL":
                    self.assertIn("draw_adjudication", checks["run_integrity"]["detail"])

    def test_spsa_ltc_command_preserves_draw_opt_out(self):
        param = dict(name="RazorBase", category="pruning", default=48, min=1, max=100, step=1)
        out = self.root / "spsa"
        for flags in ([], ["--no-draw-adjudication"]):
            with self.subTest(flags=flags):
                args = self.parser.parse_args(["spsa", "--engine", "test-engine", "--openings", str(self.book),
                                               "--params", "RazorBase", "--workers", "1", "--iterations", "1",
                                               "--pairs-per-iter", "1", "--no-nnue", "--output", str(out), *flags])
                with patch.object(mt, "query_tuneparams", return_value=[param]), \
                     patch.object(mt, "play_opening_pair", side_effect=winning_pair), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(mt.cmd_spsa(args), 0)
                summary = json.loads((out / "best_params.json").read_text())
                command = summary["validate_ltc_command"]
                self.assertEqual("--no-draw-adjudication" in command.split(), bool(flags))
                self.assertEqual(summary["draw_adjudication"], mt.resolve_draw_adjudication(args))

    def test_v2_cannot_enable_early_draws_in_the_final_report(self):
        move = "7,7"
        game = dict(end="draw_adjudicated_ply", winner=None, moves=[move], plies=1, opening_plies=0,
                    search=[dict(score=None, bound=None, nodes=1, ms=1)])

        def draw_pair(idx, opening, *unused):
            return dict(pair_idx=idx, opening_id=opening["id"], opening_moves=[], pair_bin=2,
                        cand_wins=0, draws=2, cand_losses=0, game_cand_black=game, game_cand_white=game)

        rc, out = self.match("current", draw_pair, "--max-pairs", "1", "--draw-min-ply", "1", "--draw-max-ply", "1")
        self.assertEqual(rc, 0)
        report, pairs, final = mt.load_match_dir(out)
        legacy = self.root / "legacy"
        legacy.mkdir()
        shutil.copyfile(out / "games.jsonl", legacy / "games.jsonl")
        report = dict(report, schema="momoku-sprt-match-v2")
        with patch.object(mt, "load_match_dir", return_value=(report, pairs, final)):
            audit = mt.audit_match_dir(legacy)
        self.assertEqual(audit["status"], "FAIL")
        detail = next(c["detail"] for c in audit["checks"] if c["name"] == "game_rejudge")
        self.assertIn("legacy", detail)
        self.assertIn("draw adjudication is disabled", detail)

    def test_spsa_ltc_command_preserves_evaluator_with_discoverable_weights(self):
        weight = self.root / "tuner's weights.bin"
        weight.touch()
        argv_probe = self.root / "capture arguments.py"
        argv_probe.write_text("import json, sys\nprint(json.dumps(sys.argv[1:]))\n", encoding="utf-8")
        param = dict(name="RazorBase", category="pruning", default=48, min=1, max=100, step=1)
        out = self.root / "spsa"
        for flags, expected in ((["--no-nnue"], None), ([], str(weight))):
            with self.subTest(flags=flags):
                args = self.parser.parse_args(["spsa", "--engine", "test-engine", "--openings", str(self.book),
                                               "--params", "RazorBase", "--iterations", "1", "--pairs-per-iter", "1",
                                               "--output", str(out), *flags])
                with patch.dict(mt.os.environ, MOMOKU_NNUE_WEIGHT=str(weight)), \
                     patch.object(mt, "__file__", str(argv_probe)), \
                     patch.object(mt, "query_tuneparams", return_value=[param]), \
                     patch.object(mt, "play_opening_pair", side_effect=winning_pair), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(mt.cmd_spsa(args), 0)
                    summary = json.loads((out / "best_params.json").read_text())
                    command = summary["validate_ltc_command"]
                    shell = (["powershell", "-NoProfile", "-Command", command + "\nexit $LASTEXITCODE"]
                             if mt.os.name == "nt" else ["sh", "-c", command])
                    words = json.loads(subprocess.check_output(shell, cwd=self.root, text=True))
                    match = self.parser.parse_args(words)
                self.assertEqual(summary["nnue"], expected)
                self.assertEqual(match.nnue, expected)
                self.assertEqual(match.no_nnue, expected is None)

    def test_invalid_draw_config_writes_failed_audit_without_replay(self):
        rc, out = self.match("invalid-draw-config", winning_pair, "--max-pairs", "1")
        self.assertEqual(rc, 0)
        meta, pairs, final = mt.load_match_dir(out)
        args = self.parser.parse_args(["verify-games", "--dir", str(out), "--replay", "2"])
        missing = dict(meta["draw_adjudication"])
        del missing["max_cp"]
        for bad in (missing, dict(missing, max_cp=0.5), dict(missing, max_cp=True)):
            with self.subTest(config=bad):
                broken = dict(meta, draw_adjudication=bad)
                with patch.object(mt, "load_match_dir", return_value=(broken, pairs, final)), \
                     patch.object(mt, "_replay_one") as replay, contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(mt.cmd_verify_games(args), 1)
                    replay.assert_not_called()
                audit = json.loads((out / "audit.json").read_text())
                self.assertEqual(audit["status"], "FAIL")
                self.assertEqual(audit["games_replayed"], 0)
                checks = {c["name"]: c for c in audit["checks"]}
                self.assertIn("max_cp", checks["game_rejudge"]["detail"])
                self.assertEqual(checks["determinism_replay"]["status"], "skip")

    def test_draw_adjudication_score_ply_rejudge_and_gate_guardrails(self):
        # Generate a legal non-winning move sequence (alternating rows with gaps so no five forms).
        def non_winning_moves(count):
            coords = []
            for r in range(0, 15, 2):
                for c in range(15):
                    # Pattern on each row: skip every 4th column per color to avoid 5-in-a-row.
                    if c % 5 == 4:
                        continue
                    coords.append((c, r))
                    if len(coords) >= count:
                        return [f"{x},{y}" for x, y in coords]
            raise AssertionError("not enough non-winning coordinates")

        adj = dict(mt.DEFAULT_DRAW_ADJUDICATION, min_ply=12, consec_plies=4, max_cp=20, max_ply=20)

        # 1. Valid score-adjudicated draw at ply 12 (bounded score resets streak, then 4 exact |score| <= 20).
        moves12 = non_winning_moves(12)
        scores = [50] * 7 + [0, 20, -20, 0, 5]
        search12 = [{"ms": 1, "nodes": 1, "score": score, "bound": None, "pv": [move]}
                    for move, score in zip(moves12, scores)]
        search12[7]["bound"] = "u"  # This score must not count.
        game_score = {
            "end": "draw_adjudicated_score",
            "winner": None,
            "opening_plies": 0,
            "plies": 12,
            "moves": moves12,
            "search": search12,
        }
        w, probs = mt.rejudge_game(game_score, [], draw_adj=adj)
        self.assertIsNone(w)
        self.assertEqual(probs, [])

        # Forging score-adjudicated draw with adjudication disabled must fail audit.
        _, probs_off = mt.rejudge_game(game_score, [], draw_adj=None)
        self.assertTrue(probs_off)

        # Forging score-adjudicated draw when last score exceeds max_cp must fail audit.
        forged_score = json.loads(json.dumps(game_score))
        forged_score["search"][-1]["score"] = 25
        _, probs_forged = mt.rejudge_game(forged_score, [], draw_adj=adj)
        self.assertTrue(probs_forged)

        # Continuing past the score trigger must fail audit.
        moves14 = non_winning_moves(14)
        continued = {
            "end": "draw_adjudicated_score",
            "winner": None,
            "opening_plies": 0,
            "plies": 14,
            "moves": moves14,
            "search": search12 + [{"ms": 1, "nodes": 1, "score": 0, "bound": None, "pv": [move]} for move in moves14[12:]],
        }
        _, probs_cont = mt.rejudge_game(continued, [], draw_adj=adj)
        self.assertTrue(any("continued" in p for p in probs_cont))

        # 2. Valid hard-cap ply draw at max_ply=20 when scores stay outside max_cp.
        moves20 = non_winning_moves(20)
        search20 = [{"ms": 1, "nodes": 1, "score": 45, "bound": None, "pv": [move]} for move in moves20]
        game_ply = {
            "end": "draw_adjudicated_ply",
            "winner": None,
            "opening_plies": 0,
            "plies": 20,
            "moves": moves20,
            "search": search20,
        }
        w, probs = mt.rejudge_game(game_ply, [], draw_adj=adj)
        self.assertIsNone(w)
        self.assertEqual(probs, [])

        # Mismatched end reason (claiming score instead of ply) must fail.
        wrong_reason = dict(game_ply, end="draw_adjudicated_score")
        _, probs_wrong = mt.rejudge_game(wrong_reason, [], draw_adj=adj)
        self.assertTrue(probs_wrong)

        # 3. Full cmd_match + audit_match_dir round-trip with adjudicated draws.
        def draw_pair(idx, opening, *unused):
            return {
                "pair_idx": idx,
                "opening_id": opening["id"],
                "opening_moves": [],
                "pair_bin": 2,
                "cand_wins": 0,
                "draws": 2,
                "cand_losses": 0,
                "game_cand_black": game_score,
                "game_cand_white": game_ply,
            }

        rc, out = self.match(
            "adj_draws",
            draw_pair,
            "--max-pairs",
            "2",
            "--draw-min-ply",
            "12",
            "--draw-consec-plies",
            "4",
            "--draw-max-cp",
            "20",
            "--draw-max-ply",
            "20",
        )
        self.assertEqual(rc, 0)
        rep = json.loads((out / "report.json").read_text())
        self.assertEqual(rep["draw_adjudication"], adj)
        self.assertEqual(mt.audit_match_dir(out)["status"], "PASS")

        # 4. gate_configuration accepts None or DEFAULT_DRAW_ADJUDICATION and rejects custom thresholds.
        preset = mt.PRESETS["stc"]
        opts = {"Threads": 1, "Hash": 32}
        base_rep = {
            **preset,
            "preset": "stc",
            "mode": "clock",
            "tc_ms": list(mt.parse_tc(preset["tc"])),
            "workers": 4,
            "hash_mb": 32,
            "openings_sha256": mt.sha256_file(preset["openings"]),
            "base_options": opts,
            "cand_options": opts,
            "reference_nps": mt.REFERENCE_NPS["classical"],
            "nps_probe": {"median_nps": mt.REFERENCE_NPS["classical"], "concurrency": 4},
        }
        self.assertEqual(mt.gate_configuration(base_rep, "stc", preset["openings"]), [])
        self.assertEqual(
            mt.gate_configuration({**base_rep, "draw_adjudication": None}, "stc", preset["openings"]), []
        )
        self.assertEqual(
            mt.gate_configuration(
                {**base_rep, "draw_adjudication": dict(mt.DEFAULT_DRAW_ADJUDICATION)}, "stc", preset["openings"]
            ),
            [],
        )
        self.assertEqual(
            mt.gate_configuration(
                {**base_rep, "draw_adjudication": dict(mt.LEGACY_DEFAULT_DRAW_ADJUDICATION)}, "stc", preset["openings"]
            ),
            [],
        )
        self.assertTrue(
            mt.gate_configuration({**base_rep, "draw_adjudication": adj}, "stc", preset["openings"])
        )
        self.assertTrue(
            mt.gate_configuration(
                {**base_rep, "draw_adjudication": dict(mt.DEFAULT_DRAW_ADJUDICATION, grace_cp=150)},
                "stc",
                preset["openings"],
            )
        )

    def test_draw_ply_cap_grace_deferral_and_legacy_compat(self):
        # Build a legal 15-ply sequence where Black completes five ONLY on ply 15 (indices 0..14).
        # White plays on y=14 (gapped so no five); Black plays scattered early moves then 0,0..4,0 ending at ply 15.
        moves15 = [
            "0,2", "0,14",  # 1, 2
            "2,2", "2,14",  # 3, 4
            "4,2", "4,14",  # 5, 6
            "0,0", "6,14",  # 7, 8
            "1,0", "8,14",  # 9, 10
            "2,0", "10,14",  # 11, 12
            "3,0", "12,14",  # 13, 14
            "4,0",  # 15 -> Black completes 5-in-a-row on y=0!
        ]

        def make_search(moves, scores_bounds):
            return [
                {"ms": 1, "nodes": 1, "score": sc, "bound": bd, "pv": [mv]}
                for mv, (sc, bd) in zip(moves, scores_bounds)
            ]

        adj = {"min_ply": 10, "consec_plies": 4, "max_cp": 20, "max_ply": 12, "grace_cp": 300, "grace_max_ply": 14}
        legacy_adj = {"min_ply": 10, "consec_plies": 4, "max_cp": 20, "max_ply": 12}

        # 1. Proven mate defers past max_ply=12 (even across a forced depth-1 +50 reply at ply 12!)
        #    AND defers past grace_max_ply=14 so Black wins on ply 15.
        mate_sb = [(40, None)] * 10 + [(31996, None), (50, None), (31998, None), (-31999, None), (32000, None)]
        game_mate_win = {
            "end": "five",
            "winner": "black",
            "opening_plies": 0,
            "plies": 15,
            "moves": moves15,
            "search": make_search(moves15, mate_sb),
        }
        self.assertEqual(mt.rejudge_game(game_mate_win, [], draw_adj=adj), ("black", []))
        # Under legacy 4-key dict (no grace), continuing past max_ply=12 MUST fail audit,
        # while stopping at ply 12 as draw_adjudicated_ply MUST pass!
        _, probs_legacy_cont = mt.rejudge_game(game_mate_win, [], draw_adj=legacy_adj)
        self.assertTrue(any("continued" in p for p in probs_legacy_cont))
        legacy_stop12 = {
            "end": "draw_adjudicated_ply",
            "winner": None,
            "opening_plies": 0,
            "plies": 12,
            "moves": moves15[:12],
            "search": make_search(moves15[:12], mate_sb[:12]),
        }
        self.assertEqual(mt.rejudge_game(legacy_stop12, [], draw_adj=legacy_adj), (None, []))
        # Under grace-enabled adj, stopping early at ply 12 during a proven mate MUST fail audit!
        _, probs_premature = mt.rejudge_game(legacy_stop12, [], draw_adj=adj)
        self.assertTrue(probs_premature)

        # 2. High non-mate advantage (>= grace_cp=300) defers past max_ply=12 and stops at grace_max_ply=14.
        high_sb = [(40, None)] * 10 + [(350, None), (-350, None), (420, None), (-420, None)]
        game_grace_cap = {
            "end": "draw_adjudicated_ply",
            "winner": None,
            "opening_plies": 0,
            "plies": 14,
            "moves": moves15[:14],
            "search": make_search(moves15[:14], high_sb),
        }
        self.assertEqual(mt.rejudge_game(game_grace_cap, [], draw_adj=adj), (None, []))

        # Non-mate advantage dropping below grace_cp for 2 consecutive plies terminates immediately at ply 13.
        drop_sb = [(40, None)] * 10 + [(350, None), (100, None), (-100, None)]
        game_drop13 = {
            "end": "draw_adjudicated_ply",
            "winner": None,
            "opening_plies": 0,
            "plies": 13,
            "moves": moves15[:13],
            "search": make_search(moves15[:13], drop_sb),
        }
        self.assertEqual(mt.rejudge_game(game_drop13, [], draw_adj=adj), (None, []))

        # 3. Aspiration-bound safety: unconfirmed upperbound +500 does NOT defer; confirmed lowerbound +500 / upperbound -500 DOES defer.
        unconf_sb = [(40, None)] * 11 + [(500, "u")]
        game_unconf = {
            "end": "draw_adjudicated_ply",
            "winner": None,
            "opening_plies": 0,
            "plies": 12,
            "moves": moves15[:12],
            "search": make_search(moves15[:12], unconf_sb),
        }
        self.assertEqual(mt.rejudge_game(game_unconf, [], draw_adj=adj), (None, []))

        for bd_val in ((500, "l"), (-500, "u")):
            conf_sb = [(40, None)] * 11 + [bd_val, (100, None), (-100, None)]
            game_conf = {
                "end": "draw_adjudicated_ply",
                "winner": None,
                "opening_plies": 0,
                "plies": 14,
                "moves": moves15[:14],
                "search": make_search(moves15[:14], conf_sb),
            }
            self.assertEqual(mt.rejudge_game(game_conf, [], draw_adj=adj), (None, []), bd_val)

        # 4. Validation & CLI resolution edge cases
        for bad in (
            {**legacy_adj, "grace_cp": 300},  # missing grace_max_ply
            {**legacy_adj, "grace_max_ply": 180},  # missing grace_cp
            {**adj, "grace_cp": -1},
            {**adj, "grace_max_ply": 11},  # < max_ply
            {**adj, "grace_max_ply": 226},  # > 225
            {**adj, "unexpected": 1},
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                mt.normalize_draw_adjudication(bad)

        args_200 = self.parser.parse_args(["match", "--base", sys.executable, "--draw-max-ply", "200"])
        self.assertEqual(mt.resolve_draw_adjudication(args_200)["grace_max_ply"], 225)
        args_off = self.parser.parse_args(
            ["match", "--base", sys.executable, "--draw-max-ply", "140", "--draw-grace-max-ply", "140"]
        )
        res_off = mt.resolve_draw_adjudication(args_off)
        self.assertEqual((res_off["max_ply"], res_off["grace_max_ply"]), (140, 140))
        self.assertIn("hard cap 140", mt.format_draw_adjudication(res_off))
        self.assertIn("grace to 180", mt.format_draw_adjudication(mt.DEFAULT_DRAW_ADJUDICATION))

    def test_multi_rule_validation_match_spsa_and_audit(self):
        # 1. Rule normalization & option validators accept freestyle/standard/renju and reject unsupported/mismatched rules.
        self.assertEqual(mt.normalize_rule(None), "freestyle")
        self.assertEqual(mt.normalize_rule("Standard"), "standard")
        self.assertEqual(mt.normalize_rule("Renju"), "renju")
        for bad_rule in ("caro", "", "unknown"):
            with self.subTest(bad_rule=bad_rule), self.assertRaisesRegex(ValueError, "unsupported rule"):
                mt.normalize_rule(bad_rule)

        for ok in ({}, {"Rule": "freestyle"}, {"rule": "FREESTYLE"}):
            mt.validate_options_for_rule(ok, "freestyle", "test")
        mt.validate_options_for_rule({"Rule": "standard"}, "standard", "test", require_explicit_non_freestyle=True)
        mt.validate_options_for_rule({"Rule": "renju"}, "renju", "test", require_explicit_non_freestyle=True)
        with self.assertRaisesRegex(ValueError, "missing explicit Rule='standard'"):
            mt.validate_options_for_rule({}, "standard", "test", require_explicit_non_freestyle=True)
        with self.assertRaisesRegex(ValueError, "missing explicit Rule='renju'"):
            mt.validate_options_for_rule({}, "renju", "test", require_explicit_non_freestyle=True)
        with self.assertRaisesRegex(ValueError, "duplicate UCI option 'rule'"):
            mt.validate_options_for_rule({"Rule": "standard", "rule": "standard"}, "standard", "test")
        for bad in ({"Rule": "standard"}, {"rule": "standard"}, {"Rule": "renju"}):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "does not match freestyle adjudicator"):
                mt.validate_options_for_rule(bad, "freestyle", "test")
        with self.assertRaisesRegex(ValueError, "does not match standard adjudicator"):
            mt.validate_options_for_rule({"Rule": "freestyle"}, "standard", "test")
        for bad in ({"RULE": "caro"}, {"Rule": ""}):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "unsupported rule"):
                mt.validate_options_for_rule(bad, "freestyle", "test")

        # 2. Low-level play_single_game fails fast on mismatched or unsupported Rule options before spawning engines.
        dummy_bin = self.root / "nonexistent_engine"
        for black_o, white_o, game_rule in (
            ({"Rule": "standard"}, {}, "freestyle"),
            ({}, {"rule": "standard"}, "freestyle"),
            ({"Rule": "freestyle"}, {}, "standard"),
            ({"Rule": "renju"}, {}, "standard"),
        ):
            with self.subTest(black_o=black_o, white_o=white_o, game_rule=game_rule):
                with self.assertRaises(ValueError):
                    mt.play_single_game([(7, 7)], dummy_bin, dummy_bin, black_o, white_o, "nodes", 10, 0, 5.0, rule=game_rule)

        # 3. cmd_match rejects per-side --base-opt / --cand-opt Rule=... (for both standard and freestyle)
        #    and rejects opening books declaring a mismatched rule before creating output artifacts.
        for flag in ("--base-opt", "--cand-opt"):
            for rval in ("standard", "freestyle"):
                out = self.root / f"match_rule_reject_{flag.strip('-')}_{rval}"
                args = self.parser.parse_args([
                    "match", "--base", str(self.book), "--cand", str(self.book),
                    "--openings", str(self.book), "--mode", "nodes", "--nodes", "10",
                    "--no-nnue", "--max-pairs", "1", flag, f"Rule={rval}", "--output", str(out),
                ])
                with self.assertRaises(SystemExit) as cm:
                    mt.cmd_match(args)
                self.assertIn("--rule", str(cm.exception))
                self.assertFalse((out / "match_meta.json").exists())

        freestyle_tagged_book = self.root / "freestyle_tagged.json"
        freestyle_tagged_book.write_text(json.dumps({"rule": "freestyle", "openings": [{"id": "op0", "moves": ["7,7"]}]}))
        with self.assertRaisesRegex(ValueError, "declares rule='freestyle', expected 'standard'"):
            mt.load_match_openings(freestyle_tagged_book, None, rule="standard")

        # 4. cmd_spsa rejects --fixed-opt Rule=..., supports --rule standard, queries rule-specific tuneparams,
        #    and emits --rule standard in best_params.json & validate_ltc_command.
        spsa_reject_out = self.root / "spsa_rule_reject"
        spsa_reject_args = self.parser.parse_args([
            "spsa", "--engine", str(self.book), "--openings", str(self.book),
            "--no-nnue", "--iterations", "1", "--pairs-per-iter", "1",
            "--fixed-opt", "rule=standard", "--output", str(spsa_reject_out),
        ])
        with self.assertRaisesRegex(ValueError, "--rule"):
            mt.cmd_spsa(spsa_reject_args)
        self.assertFalse(spsa_reject_out.exists())

        std_book = self.root / "std_book.json"
        std_book.write_text(json.dumps({
            "rule": "standard",
            "openings": [{"id": "std-ov", "moves": ["2,7", "5,3", "3,7", "5,4", "4,7", "5,5", "6,7", "5,6", "7,7", "0,1", "5,2", "0,3"]}],
        }))
        spsa_std_out = self.root / "spsa_std_ok"
        spsa_std_args = self.parser.parse_args([
            "spsa", "--engine", str(self.book), "--rule", "standard", "--openings", str(std_book),
            "--no-nnue", "--iterations", "1", "--pairs-per-iter", "1",
            "--hash-mb", "16", "--draw-max-cp", "12",
            "--fixed-opt", "QSearchQuietLimit=2", "--params", "RazorBase",
            "--output", str(spsa_std_out),
        ])
        fake_params = [{"name": "RazorBase", "category": "pruning", "default": 100, "min": 50, "max": 200, "step": 10}]
        seen_spsa_rules: list[str] = []
        seen_spsa_opts: list[dict] = []

        def fake_spsa_pair(
            idx, op, b_bin, c_bin, b_opts, c_opts, mode, nodes, mt_ms, wd, tc, dadj, rule="freestyle", win_adj=None
        ):
            seen_spsa_rules.append(rule)
            seen_spsa_opts.extend([dict(b_opts), dict(c_opts)])
            return winning_pair(idx, op)

        with (
            patch.object(mt, "query_tuneparams", return_value=fake_params) as qtp,
            patch.object(mt, "play_opening_pair", side_effect=fake_spsa_pair),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertEqual(mt.cmd_spsa(spsa_std_args), 0)
        qtp.assert_called_once_with(self.book.resolve(), rule="standard")
        self.assertEqual(seen_spsa_rules, ["standard"])
        self.assertTrue(all(o.get("Rule") == "standard" and o.get("QSearchQuietLimit") == "2" for o in seen_spsa_opts))
        spsa_summary = json.loads((spsa_std_out / "best_params.json").read_text(encoding="utf-8"))
        self.assertEqual(spsa_summary["rule"], "standard")
        self.assertEqual(spsa_summary["hash_mb"], 16)
        self.assertEqual(spsa_summary["fixed_options"], {"QSearchQuietLimit": "2"})
        self.assertIn("--rule standard", spsa_summary["validate_ltc_command"])
        self.assertIn("--hash-mb 16", spsa_summary["validate_ltc_command"])
        self.assertIn("--draw-max-cp 12", spsa_summary["validate_ltc_command"])
        self.assertIn("--base-opt QSearchQuietLimit=2", spsa_summary["validate_ltc_command"])
        self.assertIn("--cand-opt QSearchQuietLimit=2", spsa_summary["validate_ltc_command"])
        self.assertIn("--cand-opt RazorBase=", spsa_summary["validate_ltc_command"])

        # 5. End-to-end Standard match exercising the REAL production UciEngine.configure() ordering:
        #    Black plays (5,7) forming a 6-in-a-row -> game MUST continue -> White wins with exact 5 along x=0.
        #    Verifies real UciEngine.configure sends Rule=standard before NNUEFile, verify-games PASSES with replay=2,
        #    and report.html renders Standard.
        fake_weight = self.root / "mix9_std.bin.lz4"
        fake_weight.write_bytes(b"fake-standard-nnue")
        seen_wire_setoptions: list[list[str]] = []
        scripted_moves = ["5,7", "0,0", "14,14", "0,2", "14,13", "0,4"]
        real_uci_cls = mt.UciEngine

        class ScriptedStandardEngine(real_uci_cls):
            def __init__(self, executable, timeout=60.0):
                self.pos_moves: list[str] = []
                self.received_at = 0.0
                self._sent_setoptions: list[str] = []

            def send(self, command):
                mt.validate_uci_line(command)
                if command.startswith("setoption "):
                    self._sent_setoptions.append(command)
                elif command == "isready":
                    seen_wire_setoptions.append(list(self._sent_setoptions))
                elif command.startswith("position startpos moves "):
                    self.pos_moves = command.split("moves ", 1)[1].split()
                elif command == "position startpos":
                    self.pos_moves = []

            def wait(self, prefix, allow_info_string=False):
                self.received_at = mt.time.monotonic()
                if prefix == "uciok":
                    return ["uciok"]
                if prefix == "bestmove ":
                    ply_after_open = len(self.pos_moves) - 12
                    mv = scripted_moves[ply_after_open]
                    return [f"info depth 6 seldepth 8 score cp 15 nodes 5 pv {mv}", f"bestmove {mv}"]
                return ["readyok"]

            def close(self):
                pass

        # Directly verify real UciEngine.configure reorders reverse-order dict (NNUEFile before Rule/BoardSize).
        probe_eng = ScriptedStandardEngine(self.book)
        probe_eng.configure({"NNUEFile": str(fake_weight), "Threads": 1, "Rule": "standard", "BoardSize": 15})
        wire_names = [cmd.split("setoption name ", 1)[1].split(" value ", 1)[0] for cmd in seen_wire_setoptions[-1]]
        self.assertLess(wire_names.index("Rule"), wire_names.index("NNUEFile"))
        self.assertLess(wire_names.index("BoardSize"), wire_names.index("NNUEFile"))
        seen_wire_setoptions.clear()

        std_out = self.root / "std_match_e2e"
        std_args = self.parser.parse_args([
            "match", "--base", str(self.book), "--cand", str(self.book),
            "--rule", "standard", "--openings", str(std_book),
            "--nnue", str(fake_weight), "--mode", "nodes", "--nodes", "10",
            "--max-pairs", "1", "--min-pairs", "1", "--workers", "1",
            "--no-draw-adjudication", "--output", str(std_out),
        ])
        with patch.object(mt, "UciEngine", ScriptedStandardEngine), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_match(std_args), 0)
            audit_replay = mt.audit_match_dir(std_out, replay=2, replay_workers=1)

        self.assertGreaterEqual(len(seen_wire_setoptions), 4)
        for cmds in seen_wire_setoptions:
            names = [c.split("setoption name ", 1)[1].split(" value ", 1)[0] for c in cmds]
            self.assertIn("Rule", names)
            self.assertIn("NNUEFile", names)
            self.assertLess(names.index("Rule"), names.index("NNUEFile"))
        self.assertEqual(audit_replay["status"], "PASS")
        checks = {c["name"]: c for c in audit_replay["checks"]}
        self.assertEqual(checks["rule_adjudicator"]["status"], "pass")
        self.assertIn("standard adjudicator", checks["rule_adjudicator"]["detail"])
        self.assertEqual(checks["game_rejudge"]["status"], "pass")
        self.assertEqual(checks["determinism_replay"]["status"], "pass")
        report = json.loads((std_out / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["rule"], "standard")
        self.assertEqual(report["base_options"]["Rule"], "standard")
        self.assertEqual(report["cand_options"]["Rule"], "standard")
        html = (std_out / "report.html").read_text(encoding="utf-8")
        self.assertIn("Standard (长连不胜)", html)
        self.assertIn("规则裁判一致性", html)

        # 6. Tampering with rule metadata or omitting Rule=standard from engine options MUST fail audit!
        for label, extra in (
            ("base_opt_mismatch", {"rule": "freestyle", "base_options": {"Threads": 1, "Rule": "standard"}, "cand_options": {"Threads": 1}}),
            ("cand_opt_mismatch", {"rule": "freestyle", "base_options": {"Threads": 1}, "cand_options": {"Threads": 1, "rule": "standard"}}),
            ("std_missing_opt", {"rule": "standard", "base_options": {"Threads": 1}, "cand_options": {"Threads": 1}}),
            ("renju_missing_opt", {"rule": "renju", "base_options": {"Threads": 1}, "cand_options": {"Threads": 1}}),
            ("unsupported_caro", {"rule": "caro", "base_options": {"Threads": 1}, "cand_options": {"Threads": 1}}),
        ):
            audit_dir = self.root / f"audit_rule_reject_{label}"
            audit_dir.mkdir()
            meta = {
                "schema": "momoku-sprt-match-v3",
                "preset": "stc",
                "mode": "nodes",
                "nodes": 10,
                "elo0": 0,
                "elo1": 8,
                "alpha": 0.05,
                "beta": 0.05,
                "seed": 1,
                "min_pairs": 0,
                "planned_pairs": 1,
                "base": str(self.book),
                "base_sha256": mt.sha256_file(self.book),
                "cand": str(self.book),
                "cand_sha256": mt.sha256_file(self.book),
                "openings": str(self.book),
                "openings_sha256": mt.sha256_file(self.book),
                **extra,
            }
            (audit_dir / "match_meta.json").write_text(json.dumps(meta))
            (audit_dir / "games.jsonl").write_text("")
            audit = mt.audit_match_dir(audit_dir)
            rchecks = {c["name"]: c for c in audit["checks"]}
            self.assertEqual(audit["status"], "FAIL", label)
            self.assertEqual(rchecks["rule_adjudicator"]["status"], "fail", label)
            verify_args = self.parser.parse_args(["verify-games", "--dir", str(audit_dir), "--no-write"])
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(mt.cmd_verify_games(verify_args), 1, label)

        # Audit must also reject a Standard match pointing at a Freestyle-tagged opening book.
        mismatched_book_dir = self.root / "audit_book_rule_mismatch"
        mismatched_book_dir.mkdir()
        mismatched_meta = {
            "schema": "momoku-sprt-match-v3",
            "preset": "stc",
            "rule": "standard",
            "mode": "nodes",
            "nodes": 10,
            "elo0": 0,
            "elo1": 8,
            "alpha": 0.05,
            "beta": 0.05,
            "seed": 1,
            "min_pairs": 0,
            "planned_pairs": 1,
            "base": str(self.book),
            "base_sha256": mt.sha256_file(self.book),
            "cand": str(self.book),
            "cand_sha256": mt.sha256_file(self.book),
            "openings": str(freestyle_tagged_book),
            "openings_sha256": mt.sha256_file(freestyle_tagged_book),
            "base_options": {"Threads": 1, "Rule": "standard"},
            "cand_options": {"Threads": 1, "Rule": "standard"},
        }
        (mismatched_book_dir / "match_meta.json").write_text(json.dumps(mismatched_meta))
        (mismatched_book_dir / "games.jsonl").write_text("")
        mb_audit = mt.audit_match_dir(mismatched_book_dir)
        mb_checks = {c["name"]: c for c in mb_audit["checks"]}
        self.assertEqual(mb_audit["status"], "FAIL")
        self.assertEqual(mb_checks["opening_schedule"]["status"], "fail")
        self.assertIn("declares rule='freestyle'", mb_checks["opening_schedule"]["detail"])

        # 7. gate_configuration accepts a properly calibrated Standard report and rejects rule/probe/stopping/alias mismatches.
        std_gate_report = {
            **mt.PRESETS["stc"],
            "schema": "momoku-sprt-match-v3",
            "preset": "stc",
            "rule": "standard",
            "mode": "clock",
            "tc": mt.PRESETS["stc"]["tc"],
            "tc_ms": list(mt.parse_tc(mt.PRESETS["stc"]["tc"])),
            "reference_nps": mt.REFERENCE_NPS["classical"],
            "nps_probe": {"rule": "standard", "median_nps": mt.REFERENCE_NPS["classical"], "concurrency": 4, "depth": 16},
            "min_pairs": 12,
            "planned_pairs": mt.PRESETS["stc"]["max_pairs"],
            "base_sha256": mt.sha256_file(self.book),
            "cand_sha256": mt.sha256_file(self.book),
            "openings_sha256": mt.sha256_file(std_book),
            "base_options": {"Threads": 1, "Hash": 32, "Rule": "standard"},
            "cand_options": {"Threads": 1, "Hash": 32, "Rule": "standard"},
            "hash_mb": 32,
            "workers": 4,
            "nnue": None,
            "nnue_sha256": None,
            "draw_adjudication": dict(mt.DEFAULT_DRAW_ADJUDICATION),
        }
        self.assertEqual(mt.gate_configuration(std_gate_report, "stc", std_book, expected_rule="standard"), [])
        self.assertTrue(mt.gate_configuration(std_gate_report, "stc", std_book, expected_rule="freestyle"))
        bad_probe = {**std_gate_report, "nps_probe": {**std_gate_report["nps_probe"], "rule": "freestyle"}}
        self.assertIn("missing or inconsistent NPS calibration", mt.gate_configuration(bad_probe, "stc", std_book, expected_rule="standard"))
        # P2-1: Standard MUST reject missing nps_probe.rule (legacy missing rule is only allowed for Freestyle).
        missing_probe_rule = {**std_gate_report, "nps_probe": {k: v for k, v in std_gate_report["nps_probe"].items() if k != "rule"}}
        self.assertIn("missing or inconsistent NPS calibration", mt.gate_configuration(missing_probe_rule, "stc", std_book, expected_rule="standard"))
        # R2-P2-5: Non-integer nps_probe.depth MUST be rejected.
        bad_probe_depth = {**std_gate_report, "nps_probe": {**std_gate_report["nps_probe"], "depth": "<b>16</b>"}}
        self.assertIn("missing or inconsistent NPS calibration", mt.gate_configuration(bad_probe_depth, "stc", std_book, expected_rule="standard"))
        # R2-P1-1: Abnormally inflated min_pairs (e.g. 393 to hide an H0 crossing) MUST be rejected.
        bad_min_pairs = {**std_gate_report, "min_pairs": 393}
        self.assertTrue(any("non-standard min_pairs" in e for e in mt.gate_configuration(bad_min_pairs, "stc", std_book, expected_rule="standard")))
        # R2-P1-5: Whitespace/case-aliased Threads or Hash options MUST be rejected.
        alias_opts = {**std_gate_report, "cand_options": {"Threads": 1, "Hash": 32, "Rule": "standard", "Threads ": 4, "Hash ": 256}}
        self.assertTrue(mt.gate_configuration(alias_opts, "stc", std_book, expected_rule="standard"))
        # Formal Standard gate requires an explicit rule='standard' tag on the opening book.
        untagged_book = self.root / "untagged_std.json"
        untagged_book.write_text(json.dumps({"openings": [{"id": "u-0", "moves": ["7,7", "8,8"]}]}), encoding="utf-8")
        untagged_rep = {**std_gate_report, "openings_sha256": mt.sha256_file(untagged_book)}
        self.assertTrue(
            any("must explicitly declare rule='standard'" in e for e in mt.gate_configuration(untagged_rep, "stc", untagged_book, expected_rule="standard"))
        )

        # 8. run_builtin_bench_once omits --rule for freestyle, passes --rule standard for standard,
        #    and fails closed if a legacy binary does not confirm Rule : standard.
        bench_cmds: list[list[str]] = []

        def fake_subproc_run(cmd, **kwargs):
            bench_cmds.append(list(cmd))
            rule_line = "Rule                : standard\n" if "--rule" in cmd else ""
            out = (
                f"{rule_line}"
                "NNUE enabled        : no (AVX2/FMA)\n"
                "Total time (ms)     : 100\n"
                "Nodes searched      : 1000\n"
                "Nodes/second        : 10000\n"
                "Bench signature     : 0x1234\n"
            )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr=out)

        with patch.object(mt.subprocess, "run", side_effect=fake_subproc_run):
            r_free = mt.run_builtin_bench_once(self.book, depth=12, rule="freestyle")
            r_std = mt.run_builtin_bench_once(self.book, depth=12, rule="standard")
        self.assertNotIn("--rule", bench_cmds[0])
        self.assertIn("--rule", bench_cmds[1])
        self.assertEqual(bench_cmds[1][bench_cmds[1].index("--rule") + 1], "standard")
        self.assertEqual(r_free["rule"], "freestyle")
        self.assertEqual(r_std["rule"], "standard")

        def fake_legacy_bench(cmd, **kwargs):
            out = (
                "NNUE enabled        : no (AVX2/FMA)\n"
                "Total time (ms)     : 100\n"
                "Nodes searched      : 1000\n"
                "Nodes/second        : 10000\n"
                "Bench signature     : 0x1234\n"
            )
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr=out)

        with patch.object(mt.subprocess, "run", side_effect=fake_legacy_bench):
            with self.assertRaisesRegex(RuntimeError, "did not confirm requested rule 'standard'"):
                mt.run_builtin_bench_once(self.book, depth=12, rule="standard")

    def test_standard_security_audit_downgrade_schedule_injection_and_pr_check_hardening(self):
        # 1. P1-5: UCI control-character and keyword injection MUST be rejected at every entry point.
        for bad_val in ("100\nsetoption name Rule value freestyle", "100\rsetoption name NNUEFile value x", "100\x00"):
            with self.assertRaises(ValueError):
                mt.validate_uci_line(f"setoption name RazorBase value {bad_val}")
            with self.assertRaises(ValueError):
                mt.parse_kv_options([f"RazorBase={bad_val}"])
            with self.assertRaises(ValueError):
                mt.reject_rule_in_opts({"RazorBase": bad_val}, "test")
            with self.assertRaises(ValueError):
                mt.validate_options_for_rule({"Rule": "standard", "RazorBase": bad_val}, "standard", "test")
        with self.assertRaises(ValueError):
            mt.validate_uci_option_entry("RazorBase value 10", "20", "test")

        # 2. P1-4: run_protocol_smoke sends Rule=standard before NNUEFile for Standard, and omits Rule for Freestyle;
        #    _resolve_ctest_freestyle_weight separates Freestyle CTest weight from Standard weight.
        smoke_cmds: dict[str, list[str]] = {}
        real_uci = mt.UciEngine
        for rname in ("freestyle", "standard"):
            sent: list[str] = []

            class FakeSmokeEngine(real_uci):
                def __init__(self, binary, timeout=30.0):
                    self._lines = mt.queue.Queue()

                def send(self, command):
                    mt.validate_uci_line(command)
                    sent.append(command)
                    if command == "tuneparams":
                        self._lines.put((json.dumps([{"name": f"P{i}"} for i in range(25)]), 0.0))
                    elif "DefinitelyUnknownOption" in command:
                        self._lines.put(("info string unknown option", 0.0))

                def wait(self, prefix, allow_info_string=False):
                    if prefix == "uciok":
                        return ["id name momoku 0.0.9", "option name NNUEFile type string default <internal>", "uciok"]
                    if prefix == "bestmove ":
                        return ["bestmove 7,6"]
                    return ["readyok"]

                def close(self):
                    pass

            with patch.object(mt, "UciEngine", FakeSmokeEngine):
                mt.run_protocol_smoke(self.book, Path("std_net.bin.lz4"), rule=rname)
            smoke_cmds[rname] = sent

        self.assertFalse(any("setoption name Rule " in c for c in smoke_cmds["freestyle"]))
        std_rule_idx = smoke_cmds["standard"].index("setoption name Rule value standard")
        std_nnue_idx = smoke_cmds["standard"].index("setoption name NNUEFile value std_net.bin.lz4")
        self.assertLess(std_rule_idx, std_nnue_idx)

        free_w = self.root / "free.bin.lz4"
        std_w = self.root / "std.bin.lz4"
        free_w.write_bytes(b"free")
        std_w.write_bytes(b"std")
        with patch.object(mt, "find_default_nnue", return_value=free_w):
            self.assertEqual(mt._resolve_ctest_freestyle_weight("standard", std_w), free_w)
            self.assertEqual(mt._resolve_ctest_freestyle_weight("freestyle", free_w), free_w)
        with patch.object(mt, "find_default_nnue", return_value=None):
            self.assertIsNone(mt._resolve_ctest_freestyle_weight("standard", std_w))

        # 3. P2-1: check_bench_evidence rejects Standard bench-ab when sample rule or verify record rule is missing.
        sha = "a" * 64
        commit = "1" * 40
        sample_row = {"nodes": 100, "nps": 1000, "signature": "0x1", "nnue_info": "no (AVX2/FMA)"}
        samples = [{"order": ["base", "cand"] if i % 2 == 0 else ["cand", "base"], "base": dict(sample_row), "cand": dict(sample_row)} for i in range(9)]
        ab_missing_sample_rule = {
            "schema": "momoku-bench-ab-v1",
            "rule": "standard",
            "base": str(self.book),
            "cand": str(self.book),
            "base_sha256": sha,
            "cand_sha256": sha,
            "base_bridge_sha256": None,
            "cand_bridge_sha256": None,
            "nnue": None,
            "nnue_sha256": None,
            "samples": samples,
            **mt.summarize_bench_pairs(samples),
        }
        v_rec_no_rule = {
            "git_rev": commit[:7],
            "git_commit": commit,
            "configuration": "Release",
            "build_settings": {"CMAKE_CXX_COMPILER_ID": "GNU"},
            "engine_isa": "AVX2",
            "nnue_static_link": True,
            "engine_sha256": sha,
            "engine_bridge_sha256": None,
            "nnue_sha256": None,
        }
        errs = mt.check_bench_evidence(ab_missing_sample_rule, v_rec_no_rule, v_rec_no_rule, commit, commit, False)
        self.assertTrue(any("missing rule for standard bench-ab" in e for e in errs))
        self.assertTrue(any("verification record missing rule" in e for e in errs))
        samples_with_rule = [
            {"order": s["order"], "base": {**s["base"], "rule": "standard"}, "cand": {**s["cand"], "rule": "standard"}}
            for s in samples
        ]
        ab_valid_std = {**ab_missing_sample_rule, "samples": samples_with_rule, **mt.summarize_bench_pairs(samples_with_rule)}
        v_rec_std = {**v_rec_no_rule, "rule": "standard"}
        self.assertEqual(mt.check_bench_evidence(ab_valid_std, v_rec_std, v_rec_std, commit, commit, False), [])

        # 4. Build genuine, 100%-audit-passing H1_ACCEPTED matches (both real frozen Freestyle and Standard)
        #    and verify every single-field adversarial mutation fails BOTH audit_match_dir and cmd_pr_check!
        #    (Covers R2-P1-1..R2-P1-5, R2-P2-1, R2-P2-5, P1-1, P1-2, P1-6, T-R2-1, T-R2-2.)
        std_stc_book = self.root / "stc_standard_256.json"
        std_ltc_book = self.root / "ltc_standard_256.json"
        std_stc_book.write_text(json.dumps({"rule": "standard", "openings": [{"id": "s-1", "moves": ["7,7", "8,8"]}]}), encoding="utf-8")
        std_ltc_book.write_text(json.dumps({"rule": "standard", "openings": [{"id": "l-1", "moves": ["6,6", "8,8"]}]}), encoding="utf-8")

        def make_exact5_game(op_moves: list[str], winner: str, mode: str, base_ms: float, inc_ms: float) -> dict:
            used_rows = {int(m.split(",")[1]) for m in op_moves}
            empty_rows = [r for r in range(15) if r not in used_rows]
            win_row, lose_row = empty_rows[0], empty_rows[1]
            moves = list(op_moves)
            w_idx = 0
            l_idx = 0
            win_line = [f"{x},{win_row}" for x in range(5)]
            lose_line = [f"{x},{lose_row}" for x in (0, 2, 4, 6, 8, 10, 12)]
            while True:
                to_move = "black" if len(moves) % 2 == 0 else "white"
                if to_move == winner:
                    moves.append(win_line[w_idx])
                    w_idx += 1
                    if w_idx == 5:
                        break
                else:
                    moves.append(lose_line[l_idx])
                    l_idx += 1
            open_len = len(op_moves)
            search_tel = []
            clk = {"black": base_ms, "white": base_ms}
            for k in range(len(moves) - open_len):
                mv = moves[open_len + k]
                entry: dict = {"depth": 8, "seldepth": 10, "nodes": 50, "ms": 5.0, "score": 50, "bound": None, "pv": [mv]}
                if mode == "clock":
                    side = "black" if (open_len + k) % 2 == 0 else "white"
                    clk[side] = clk[side] - 5.0 + inc_ms
                    entry["clock"] = round(clk[side], 1)
                search_tel.append(entry)
            return {
                "winner": winner,
                "end": "five",
                "plies": len(moves),
                "opening_plies": open_len,
                "moves": moves,
                "search": search_tel,
            }

        def build_clean_match_dir(
            dirname: str,
            book_path: Path,
            preset_name: str,
            *,
            rule: str = "standard",
            mode: str = "clock",
            bin_sequence: list[int] | None = None,
            min_pairs: int = 12,
            planned_pairs: int | None = None,
            seed: int = 1,
            opening_id_override: str | None = None,
        ) -> Path:
            out_d = self.root / dirname
            out_d.mkdir()
            b_data = json.loads(book_path.read_text(encoding="utf-8"))
            sched = list(b_data["openings"])
            mt.random.Random(seed).shuffle(sched)
            tc_val = mt.PRESETS[preset_name]["tc"]
            base_ms, inc_ms = mt.parse_tc(tc_val)
            seq_bins = bin_sequence if bin_sequence is not None else ([4] * 130)
            pent = [0, 0, 0, 0, 0]
            wins = draws = losses = 0
            pair_lines = []
            for idx, pbin in enumerate(seq_bins):
                op = sched[idx % len(sched)]
                op_id = opening_id_override if (opening_id_override and idx == 0) else op["id"]
                op_moves = ["5,5", "8,8"] if (opening_id_override and idx == 0) else list(op["moves"])
                if pbin == 4:
                    cb_win, cw_win = "black", "white"
                    cw, cd, cl = 2, 0, 0
                elif pbin == 0:
                    cb_win, cw_win = "white", "black"
                    cw, cd, cl = 0, 0, 2
                else:
                    cb_win, cw_win = "black", "black"
                    cw, cd, cl = 1, 0, 1
                pair_rec = {
                    "seq": idx + 1,
                    "pair_idx": idx,
                    "opening_id": op_id,
                    "opening_moves": op_moves,
                    "pair_bin": pbin,
                    "cand_wins": cw,
                    "draws": cd,
                    "cand_losses": cl,
                    "game_cand_black": make_exact5_game(op_moves, cb_win, mode, base_ms, inc_ms),
                    "game_cand_white": make_exact5_game(op_moves, cw_win, mode, base_ms, inc_ms),
                }
                pair_lines.append(json.dumps(pair_rec) + "\n")
                pent[pbin] += 1
                wins += cw
                draws += cd
                losses += cl
            games_file = out_d / "games.jsonl"
            games_file.write_text("".join(pair_lines), encoding="utf-8")
            p_elo0 = mt.PRESETS[preset_name]["elo0"]
            p_elo1 = mt.PRESETS[preset_name]["elo1"]
            sprt_obj = mt.compute_pentanomial_sprt(pent, wins, draws, losses, p_elo0, p_elo1, 0.05, 0.05)
            sprt_dict = mt.dataclasses.asdict(sprt_obj)
            sprt_dict["status"] = (
                sprt_obj.status if (sprt_obj.status != "running" and sprt_obj.pairs >= min_pairs) else "INCONCLUSIVE"
            )
            eff_planned = planned_pairs if planned_pairs is not None else max(len(seq_bins), mt.PRESETS[preset_name]["max_pairs"])
            base_opts: dict = {"Threads": 1, "Hash": 32}
            cand_opts: dict = {"Threads": 1, "Hash": 32}
            if rule != "freestyle":
                base_opts["Rule"] = rule
                cand_opts["Rule"] = rule
            meta_cfg: dict = {
                "schema": "momoku-sprt-match-v3",
                "preset": preset_name,
                "rule": rule,
                "mode": mode,
                "elo0": p_elo0,
                "elo1": p_elo1,
                "alpha": 0.05,
                "beta": 0.05,
                "seed": seed,
                "min_pairs": min_pairs,
                "planned_pairs": eff_planned,
                "workers": 1,
                "hash_mb": 32,
                "base": str(self.book),
                "base_sha256": mt.sha256_file(self.book),
                "cand": str(self.book),
                "cand_sha256": mt.sha256_file(self.book),
                "nnue": None,
                "nnue_sha256": None,
                "openings": str(book_path),
                "openings_sha256": mt.sha256_file(book_path),
                "base_options": base_opts,
                "cand_options": cand_opts,
                "draw_adjudication": dict(mt.DEFAULT_DRAW_ADJUDICATION),
            }
            if mode == "clock":
                meta_cfg.update({
                    "tc": tc_val,
                    "tc_ms": [base_ms, inc_ms],
                    "tc_scale": 1.0,
                    "reference_nps": mt.REFERENCE_NPS["classical"],
                    "nps_probe": {"rule": rule, "median_nps": mt.REFERENCE_NPS["classical"], "concurrency": 1, "depth": 16},
                })
            elif mode == "nodes":
                meta_cfg["nodes"] = 100
            (out_d / "match_meta.json").write_text(json.dumps(meta_cfg), encoding="utf-8")
            rep = {
                **meta_cfg,
                "games_sha256": mt.sha256_file(games_file),
                "unscored_pairs": 0,
                "unscored_sha256": None,
                "run_errors": [],
                "time_forfeits": 0,
                "sprt": sprt_dict,
            }
            (out_d / "report.json").write_text(json.dumps(rep), encoding="utf-8")
            return out_d

        # Compute exact first H1_ACCEPTED crossing for STC/LTC all-WW, and exact H0->H1 reversal sequence.
        stc_elo0, stc_elo1 = mt.PRESETS["stc"]["elo0"], mt.PRESETS["stc"]["elo1"]
        h1_ww_n = next(
            n for n in range(17, 600)
            if mt.compute_pentanomial_sprt([0, 0, 0, 0, n], 2 * n, 0, 0, stc_elo0, stc_elo1).status == "H1_ACCEPTED"
        )
        h0_ll_n = next(
            n for n in range(17, 600)
            if mt.compute_pentanomial_sprt([n, 0, 0, 0, 0], 0, 0, 2 * n, stc_elo0, stc_elo1).status == "H0_REJECTED"
        )
        h0_then_h1_ww = next(
            m for m in range(1, 2000)
            if mt.compute_pentanomial_sprt([h0_ll_n, 0, 0, 0, m], 2 * m, 0, 2 * h0_ll_n, stc_elo0, stc_elo1).status == "H1_ACCEPTED"
        )
        h0_h1_seq = ([0] * h0_ll_n) + ([4] * h0_then_h1_ww)

        # First verify CLEAN baselines pass audit (0 failures, 0 skips) AND frozen Freestyle STC+LTC passes cmd_pr_check == 0!
        clean_std_stc = build_clean_match_dir("std_clean_h1_stc", std_stc_book, "stc", rule="standard", bin_sequence=[4] * h1_ww_n)
        clean_std_audit = mt.audit_match_dir(clean_std_stc, expected_book=std_stc_book)
        self.assertEqual(clean_std_audit["status"], "PASS", clean_std_audit)
        self.assertEqual([c for c in clean_std_audit["checks"] if c["status"] != "pass"], [])

        clean_free_stc = build_clean_match_dir("free_clean_h1_stc", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        clean_free_ltc = build_clean_match_dir("free_clean_h1_ltc", mt.DEFAULT_LTC_OPENINGS, "ltc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        self.assertEqual(mt.audit_match_dir(clean_free_stc, expected_book=mt.DEFAULT_STC_OPENINGS)["status"], "PASS")
        self.assertEqual(mt.audit_match_dir(clean_free_ltc, expected_book=mt.DEFAULT_LTC_OPENINGS)["status"], "PASS")
        head_commit = subprocess.check_output(
            ["git", "rev-parse", "--verify", "HEAD^{commit}"], cwd=mt.REPO_ROOT, text=True
        ).strip()
        vr_free = {
            "schema": "momoku-verify-v1",
            "rule": "freestyle",
            "git_commit": head_commit,
            "git_rev": head_commit[:7],
            "engine_sha256": mt.sha256_file(self.book),
            "nnue_sha256": None,
            "checks": {"build": "PASS", "ctest": "PASS", "protocol_smoke": "PASS", "asan_ubsan": "PASS"},
            "bench_classical": {"rule": "freestyle", "nodes": 1000, "nps": 50000, "signature": "0x1", "nnue_info": "no (AVX2/FMA)"},
        }
        vr_free_path = self.root / "vr_free.json"
        vr_free_path.write_text(json.dumps(vr_free), encoding="utf-8")
        pr_clean_args = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(vr_free_path),
            "--stc-report", str(clean_free_stc / "report.json"),
            "--ltc-report", str(clean_free_ltc / "report.json"),
        ])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(mt.cmd_pr_check(pr_clean_args), 0)

        # Mismatched git_commit on verify-report fails pr-check.
        vr_wrong_commit_path = self.root / "vr_wrong_commit.json"
        vr_wrong_commit_path.write_text(json.dumps({**vr_free, "git_commit": "0" * 40}), encoding="utf-8")
        pr_wrong_commit = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(vr_wrong_commit_path),
            "--stc-report", str(clean_free_stc / "report.json"),
        ])
        stderr_wc = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_wc):
            self.assertEqual(mt.cmd_pr_check(pr_wrong_commit), 1)
        self.assertIn("git_commit", stderr_wc.getvalue())

        # (a) R2-P1-1: H0-at-first-bound then H1-reversal with min_pairs deleted from match_meta OR inflated MUST FAIL audit/pr-check!
        h0_h1_del = build_clean_match_dir(
            "free_h0_h1_del", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle",
            bin_sequence=h0_h1_seq, min_pairs=len(h0_h1_seq),
        )
        mm_del = json.loads((h0_h1_del / "match_meta.json").read_text(encoding="utf-8"))
        mm_del.pop("min_pairs")
        (h0_h1_del / "match_meta.json").write_text(json.dumps(mm_del), encoding="utf-8")
        del_audit = mt.audit_match_dir(h0_h1_del, expected_book=mt.DEFAULT_STC_OPENINGS)
        self.assertEqual(del_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in del_audit["checks"]}["run_integrity"], "fail")

        h0_h1_inflated = build_clean_match_dir(
            "free_h0_h1_inflated", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle",
            bin_sequence=h0_h1_seq, min_pairs=len(h0_h1_seq),
        )
        stderr_393 = io.StringIO()
        pr_393 = self.parser.parse_args(["pr-check", "--base-ref", "HEAD", "--stc-report", str(h0_h1_inflated / "report.json")])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_393):
            self.assertEqual(mt.cmd_pr_check(pr_393), 1)
        self.assertIn("non-standard min_pairs", stderr_393.getvalue())

        # (b) R2-P1-2: Deleting base_sha256 fails artifact_hashes, skips determinism_replay (0 replays), and fails pr-check!
        nodig_dir = build_clean_match_dir("std_no_base_sha", std_stc_book, "stc", rule="standard", mode="nodes", bin_sequence=[4], min_pairs=1, planned_pairs=1)
        for fn in ("match_meta.json", "report.json"):
            p = nodig_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d.pop("base_sha256", None)
            p.write_text(json.dumps(d), encoding="utf-8")
        with patch.object(mt, "play_single_game") as replay_spy:
            nodig_audit = mt.audit_match_dir(nodig_dir, replay=2, expected_book=std_stc_book)
        replay_spy.assert_not_called()
        nodig_checks = {c["name"]: c["status"] for c in nodig_audit["checks"]}
        self.assertEqual(nodig_audit["status"], "FAIL")
        self.assertEqual(nodig_checks["artifact_hashes"], "fail")
        self.assertEqual(nodig_checks["determinism_replay"], "skip")

        # (c) R2-P1-3: Cross-rule verify report (Standard verify paired with Freestyle match WITHOUT bench-ab) MUST FAIL pr-check!
        vr_std_mismatch = {**vr_free, "rule": "standard", "bench_classical": {**vr_free["bench_classical"], "rule": "standard"}}
        vr_std_path = self.root / "vr_std_mismatch.json"
        vr_std_path.write_text(json.dumps(vr_std_mismatch), encoding="utf-8")
        pr_xrule = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(vr_std_path),
            "--stc-report", str(clean_free_stc / "report.json"),
        ])
        stderr_xrule = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_xrule):
            self.assertEqual(mt.cmd_pr_check(pr_xrule), 1)
        self.assertIn("differs from expected 'freestyle'", stderr_xrule.getvalue())

        # (d) R2-P1-4 & R3-P1-2 & T-R3-2: Prebuilt review-pr positive control (APPROVE_NFC_PERF) vs
        # missing checks / missing sanitizer (NEEDS_MANUAL_REVIEW) vs explicit FAIL (BLOCKED_VERIFY_FAIL).
        fake_base_bin = self.root / "fake_prebuilt_base_bin"
        fake_cand_bin = self.root / "fake_prebuilt_cand_bin"
        fake_base_bin.write_bytes(b"prebuilt-base-bin")
        fake_cand_bin.write_bytes(b"prebuilt-cand-bin")
        vr_base_ok = {
            **v_rec_std,
            "git_commit": head_commit,
            "git_rev": head_commit[:7],
            "engine_sha256": mt.sha256_file(fake_base_bin),
            "checks": {"build": "PASS", "ctest": "PASS", "protocol_smoke": "PASS", "asan_ubsan": "SKIPPED"},
            "bench_classical": {"rule": "standard", "nodes": 100, "nps": 10000, "signature": "0x1", "nnue_info": "no (AVX2/FMA)"},
        }
        vr_cand_ok = {
            **v_rec_std,
            "git_commit": head_commit,
            "git_rev": head_commit[:7],
            "engine_sha256": mt.sha256_file(fake_cand_bin),
            "checks": {"build": "PASS", "ctest": "PASS", "protocol_smoke": "PASS", "asan_ubsan": "PASS"},
            "bench_classical": {"rule": "standard", "nodes": 100, "nps": 10500, "signature": "0x1", "nnue_info": "no (AVX2/FMA)"},
        }
        def fast_cand_bench(binary, **kwargs):
            is_cand = Path(binary).resolve() == fake_cand_bin.resolve()
            return {"rule": "standard", "nodes": 100, "nps": 10500 if is_cand else 10000, "signature": "0x1", "time_ms": 10, "nnue_info": "no (AVX2/FMA)"}

        def run_prebuilt_review(tag: str, b_rec: dict, c_rec: dict) -> tuple[int, dict]:
            bp = self.root / f"vr_base_{tag}.json"
            cp = self.root / f"vr_cand_{tag}.json"
            bp.write_text(json.dumps(b_rec), encoding="utf-8")
            cp.write_text(json.dumps(c_rec), encoding="utf-8")
            out_r = self.root / f"rev_{tag}"
            args_r = self.parser.parse_args([
                "review-pr", "--rule", "standard", "--no-nnue",
                "--base-ref", head_commit, "--cand-ref", head_commit,
                "--base-bin", str(fake_base_bin), "--cand-bin", str(fake_cand_bin),
                "--base-verify-report", str(bp), "--verify-report", str(cp),
                "--openings", str(std_stc_book), "--bench-rounds", "9", "--output", str(out_r),
            ])
            with patch.object(mt, "run_builtin_bench_once", side_effect=fast_cand_bench), contextlib.redirect_stdout(io.StringIO()):
                rc_r = mt.cmd_review_pr(args_r)
            return rc_r, json.loads((out_r / "review.json").read_text(encoding="utf-8"))

        rc_ok, rj_ok = run_prebuilt_review("clean_ok", vr_base_ok, vr_cand_ok)
        self.assertEqual((rc_ok, rj_ok["verdict"]), (0, "APPROVE_NFC_PERF"), rj_ok)
        rc_noasan, rj_noasan = run_prebuilt_review("cand_noasan", vr_base_ok, {**vr_cand_ok, "checks": {**vr_cand_ok["checks"], "asan_ubsan": "SKIPPED"}})
        self.assertEqual(rj_noasan["verdict"], "NEEDS_MANUAL_REVIEW", rj_noasan)
        rc_nobs, rj_nobs = run_prebuilt_review("base_empty_checks", {**vr_base_ok, "checks": {}}, vr_cand_ok)
        self.assertEqual(rj_nobs["verdict"], "NEEDS_MANUAL_REVIEW", rj_nobs)
        rc_fail, rj_fail = run_prebuilt_review("cand_fail", vr_base_ok, {**vr_cand_ok, "checks": {**vr_cand_ok["checks"], "ctest": "FAIL"}})
        self.assertEqual((rc_fail, rj_fail["verdict"]), (1, "BLOCKED_VERIFY_FAIL"), rj_fail)

        # Also verify pr-check --bench-ab-report rejects failing base_verify (R3-P1-2).
        ab_json_path = self.root / "rev_clean_ok" / "bench_ab.json"
        vr_base_fail_path = self.root / "vr_base_fail_ab.json"
        vr_base_fail_path.write_text(json.dumps({**vr_base_ok, "checks": {**vr_base_ok["checks"], "ctest": "FAIL"}}), encoding="utf-8")
        pr_ab_fail = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(self.root / "vr_cand_clean_ok.json"),
            "--base-verify-report", str(vr_base_fail_path),
            "--bench-ab-report", str(ab_json_path),
        ])
        stderr_ab = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_ab):
            self.assertEqual(mt.cmd_pr_check(pr_ab_fail), 1)
        self.assertIn("base verify: verification check(s) FAILED", stderr_ab.getvalue())

        # Also verify R5-P2-1 & T-R5-2: pure NNUE bench-ab pr-check symmetrically requires bench_nnue on BOTH base and cand!
        nnue_ab_w = self.root / "std_ab_net.bin.lz4"
        nnue_ab_w.write_bytes(b"std-nnue-ab-weight")
        nnue_ab_sha = mt.sha256_file(nnue_ab_w)
        ab_nnue_path = self.root / "bench_ab_nnue_std.json"
        ab_nnue_args = self.parser.parse_args([
            "bench-ab", "--rule", "standard",
            "--base", str(fake_base_bin), "--cand", str(fake_cand_bin),
            "--nnue", str(nnue_ab_w), "--rounds", "9", "--output", str(ab_nnue_path),
        ])
        def fast_cand_nnue_bench(binary, **kwargs):
            is_cand = Path(binary).resolve() == fake_cand_bin.resolve()
            return {"rule": "standard", "nodes": 100, "nps": 10500 if is_cand else 10000, "signature": "0x2", "time_ms": 10, "nnue_info": "yes (AVX2/FMA)"}
        with patch.object(mt, "run_builtin_bench_once", side_effect=fast_cand_nnue_bench), contextlib.redirect_stdout(io.StringIO()):
            mt.cmd_bench_ab(ab_nnue_args)
        vr_ab_base_nnue = {
            **vr_base_ok,
            "nnue_sha256": nnue_ab_sha,
            "bench_nnue": {"rule": "standard", "nodes": 100, "nps": 10000, "signature": "0x2", "nnue_info": "yes (AVX2/FMA)"},
        }
        vr_ab_cand_nnue = {
            **vr_cand_ok,
            "nnue_sha256": nnue_ab_sha,
            "bench_nnue": {"rule": "standard", "nodes": 100, "nps": 10500, "signature": "0x2", "nnue_info": "yes (AVX2/FMA)"},
        }
        for tag_ab, b_obj, c_obj, exp_rc, exp_msg in (
            ("both_ok", vr_ab_base_nnue, vr_ab_cand_nnue, 0, ""),
            ("base_missing_bnnue", {k: v for k, v in vr_ab_base_nnue.items() if k != "bench_nnue"}, vr_ab_cand_nnue, 1, "base verify: missing bench_nnue"),
            ("cand_missing_bnnue", vr_ab_base_nnue, {k: v for k, v in vr_ab_cand_nnue.items() if k != "bench_nnue"}, 1, "cand verify: missing bench_nnue"),
        ):
            bp_ab = self.root / f"vr_ab_base_{tag_ab}.json"
            cp_ab = self.root / f"vr_ab_cand_{tag_ab}.json"
            bp_ab.write_text(json.dumps(b_obj), encoding="utf-8")
            cp_ab.write_text(json.dumps(c_obj), encoding="utf-8")
            pr_ab_nnue = self.parser.parse_args([
                "pr-check", "--base-ref", "HEAD",
                "--verify-report", str(cp_ab),
                "--base-verify-report", str(bp_ab),
                "--bench-ab-report", str(ab_nnue_path),
            ])
            err_buf = io.StringIO()
            with (
                patch.object(mt, "git_rev_short", return_value=head_commit[:7]),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(err_buf),
            ):
                self.assertEqual(mt.cmd_pr_check(pr_ab_nnue), exp_rc, (tag_ab, err_buf.getvalue()))
            if exp_msg:
                self.assertIn(exp_msg, err_buf.getvalue())

        # (e) R2-P1-5 & T-R3-1: Whitespace-aliased Threads/Hash in UciEngine.configure and frozen Freestyle pr-check MUST FAIL!
        with self.assertRaises(ValueError):
            mt.canonicalize_uci_options({"Threads": 1, "Threads ": 4}, "alias-test")
        alias_dir = build_clean_match_dir("free_alias_opts", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        for fn in ("match_meta.json", "report.json"):
            p = alias_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["cand_options"]["Threads "] = 4
            p.write_text(json.dumps(d), encoding="utf-8")
        pr_alias = self.parser.parse_args(["pr-check", "--base-ref", "HEAD", "--stc-report", str(alias_dir / "report.json")])
        stderr_alias = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_alias):
            self.assertEqual(mt.cmd_pr_check(pr_alias), 1)
        self.assertIn("leading or trailing whitespace", stderr_alias.getvalue())

        # (f) P1-1: Downgrading a Standard match to legacy v2 without match_meta / games_sha256 / telemetry MUST FAIL audit.
        v2_dir = build_clean_match_dir("std_v2_downgrade", std_stc_book, "stc", rule="standard", bin_sequence=[4] * h1_ww_n)
        (v2_dir / "match_meta.json").unlink()
        v2_rep = json.loads((v2_dir / "report.json").read_text(encoding="utf-8"))
        v2_rep["schema"] = "momoku-sprt-match-v2"
        v2_rep.pop("games_sha256", None)
        v2_rep.pop("draw_adjudication", None)
        (v2_dir / "report.json").write_text(json.dumps(v2_rep), encoding="utf-8")
        v2_lines = []
        for raw_ln in (v2_dir / "games.jsonl").read_text(encoding="utf-8").splitlines():
            p_obj = json.loads(raw_ln)
            p_obj["game_cand_black"].pop("search", None)
            p_obj["game_cand_white"].pop("search", None)
            v2_lines.append(json.dumps(p_obj) + "\n")
        (v2_dir / "games.jsonl").write_text("".join(v2_lines), encoding="utf-8")
        v2_audit = mt.audit_match_dir(v2_dir, expected_book=std_stc_book)
        v2_checks = {c["name"]: c["status"] for c in v2_audit["checks"]}
        self.assertEqual(v2_audit["status"], "FAIL")
        self.assertEqual(v2_checks["run_integrity"], "fail")
        self.assertEqual(v2_checks["games_log_integrity"], "fail")
        self.assertEqual(v2_checks["search_budget"], "fail")

        # (g) P1-2 & T-R3-1: Clearing openings="" while swapping logged openings MUST FAIL audit(expected_book=...) and pr-check.
        empty_op_dir = build_clean_match_dir("free_empty_openings", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n, opening_id_override="cherry-picked-0")
        for fn in ("match_meta.json", "report.json"):
            p = empty_op_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["openings"] = ""
            p.write_text(json.dumps(d), encoding="utf-8")
        empty_audit = mt.audit_match_dir(empty_op_dir, expected_book=mt.DEFAULT_STC_OPENINGS)
        self.assertEqual(empty_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in empty_audit["checks"]}["opening_schedule"], "fail")
        pr_empty = self.parser.parse_args(["pr-check", "--base-ref", "HEAD", "--stc-report", str(empty_op_dir / "report.json")])
        stderr_empty = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_empty):
            self.assertEqual(mt.cmd_pr_check(pr_empty), 1)
        self.assertIn("opening_schedule", stderr_empty.getvalue())

        # (j) R3-P2-5 & R4-P1-1: Classical NNUEFile=<internal>/default MUST pass, while case-mismatched
        #     "Default" / "<INTERNAL>" MUST be treated as external files (matching C++ exact-case semantics)!
        for sentinel in ("<internal>", "default"):
            int_dir = build_clean_match_dir(f"free_internal_{sentinel.strip('<>')}", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
            for fn in ("match_meta.json", "report.json"):
                p = int_dir / fn
                d = json.loads(p.read_text(encoding="utf-8"))
                d["cand_options"]["NNUEFile"] = sentinel
                p.write_text(json.dumps(d), encoding="utf-8")
            int_audit = mt.audit_match_dir(int_dir, expected_book=mt.DEFAULT_STC_OPENINGS)
            self.assertEqual(int_audit["status"], "PASS", int_audit)
            int_rep = json.loads((int_dir / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(mt.gate_configuration(int_rep, "stc", mt.DEFAULT_STC_OPENINGS, expected_rule="freestyle"), [])

        for non_sentinel in ("Default", "<INTERNAL>", ""):
            self.assertFalse(mt._is_internal_nnue_value(non_sentinel))
            self.assertFalse(mt._nnue_options_match_calibration({"Threads": 1, "Hash": 32, "NNUEFile": non_sentinel}, None))
        cap_dir = build_clean_match_dir("free_case_Default", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        for fn in ("match_meta.json", "report.json"):
            p = cap_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["cand_options"]["NNUEFile"] = "Default"
            p.write_text(json.dumps(d), encoding="utf-8")
        cap_audit = mt.audit_match_dir(cap_dir, expected_book=mt.DEFAULT_STC_OPENINGS)
        self.assertEqual(cap_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in cap_audit["checks"]}["artifact_hashes"], "fail")
        cap_rep = json.loads((cap_dir / "report.json").read_text(encoding="utf-8"))
        self.assertIn("NNUE differs from the calibrated network", mt.gate_configuration(cap_rep, "stc", mt.DEFAULT_STC_OPENINGS))

        # (j2) R4-P2-1: One-sided external NNUE debugging run (no common nnue, cand_NNUEFile hashed) MUST PASS audit!
        oneside_dir = build_clean_match_dir("std_oneside_nnue", std_stc_book, "stc", rule="standard", mode="nodes", bin_sequence=[4], min_pairs=1, planned_pairs=1)
        for fn in ("match_meta.json", "report.json"):
            p = oneside_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["cand_options"]["NNUEFile"] = str(std_w)
            d["cand_NNUEFile"] = str(std_w)
            d["cand_NNUEFile_sha256"] = mt.sha256_file(std_w)
            p.write_text(json.dumps(d), encoding="utf-8")
        oneside_audit = mt.audit_match_dir(oneside_dir, expected_book=std_stc_book)
        self.assertEqual(oneside_audit["status"], "PASS", oneside_audit)

        # (j3) R4-P2-2 & T-R4-1: NNUE match paired with verify missing bench_nnue MUST FAIL pr-check!
        nnue_match_dir = build_clean_match_dir("free_nnue_h1_stc", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        free_w = self.root / "free_fake_net.bin.lz4"
        free_w.write_bytes(b"fake-freestyle-nnue-weight")
        free_w_sha = mt.sha256_file(free_w)
        for fn in ("match_meta.json", "report.json"):
            p = nnue_match_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["nnue"] = str(free_w)
            d["nnue_sha256"] = free_w_sha
            d["reference_nps"] = mt.REFERENCE_NPS["nnue"]
            d["nps_probe"]["median_nps"] = mt.REFERENCE_NPS["nnue"]
            d["base_options"]["NNUEFile"] = str(free_w)
            d["cand_options"]["NNUEFile"] = str(free_w)
            p.write_text(json.dumps(d), encoding="utf-8")
        vr_nnue_ok = {
            **vr_free,
            "nnue_sha256": free_w_sha,
            "bench_nnue": {"rule": "freestyle", "nodes": 500, "nps": 20000, "signature": "0x2", "nnue_info": "yes (AVX2/FMA)"},
        }
        vr_nnue_ok_path = self.root / "vr_nnue_ok.json"
        vr_nnue_ok_path.write_text(json.dumps(vr_nnue_ok), encoding="utf-8")
        pr_nnue_ok = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(vr_nnue_ok_path),
            "--stc-report", str(nnue_match_dir / "report.json"),
        ])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(mt.cmd_pr_check(pr_nnue_ok), 0)
        vr_no_bnnue_path = self.root / "vr_nnue_missing_bench.json"
        vr_no_bnnue_path.write_text(json.dumps({k: v for k, v in vr_nnue_ok.items() if k != "bench_nnue"}), encoding="utf-8")
        pr_no_bnnue = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD",
            "--verify-report", str(vr_no_bnnue_path),
            "--stc-report", str(nnue_match_dir / "report.json"),
        ])
        stderr_bnnue = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr_bnnue):
            self.assertEqual(mt.cmd_pr_check(pr_no_bnnue), 1)
        self.assertIn("missing bench_nnue", stderr_bnnue.getvalue())

        # (j4) R4-P2-4: Standard pure-NFC review-pr succeeds WITHOUT any Standard opening book configured!
        rev_nobook_out = self.root / "rev_std_nfc_nobook"
        args_nobook = self.parser.parse_args([
            "review-pr", "--rule", "standard", "--no-nnue",
            "--base-ref", head_commit, "--cand-ref", head_commit,
            "--base-bin", str(fake_base_bin), "--cand-bin", str(fake_cand_bin),
            "--base-verify-report", str(self.root / "vr_base_clean_ok.json"),
            "--verify-report", str(self.root / "vr_cand_clean_ok.json"),
            "--bench-rounds", "9", "--output", str(rev_nobook_out),
        ])
        with (
            patch.object(mt, "find_private_openings", return_value=None),
            patch.object(mt, "DEFAULT_STANDARD_LTC_OPENINGS", self.root / "nonexistent_std_ltc.json"),
            patch.object(mt, "run_builtin_bench_once", side_effect=fast_cand_bench),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            rc_nb = mt.cmd_review_pr(args_nobook)
        rj_nb = json.loads((rev_nobook_out / "review.json").read_text(encoding="utf-8"))
        self.assertEqual((rc_nb, rj_nb["verdict"]), (0, "APPROVE_NFC_PERF"), rj_nb)

        # (j5) R4-P2-3: Standard SPSA rejects overlap with a configured Freestyle private blind book!
        priv_free_book = self.root / "priv_free_overlap.json"
        priv_free_book.write_text(json.dumps({"openings": [{"id": "pf0", "moves": ["7,7", "8,8"]}]}), encoding="utf-8")
        std_overlap_spsa = self.root / "std_spsa_overlap.json"
        std_overlap_spsa.write_text(json.dumps({"rule": "standard", "openings": [{"id": "so0", "moves": ["7,7", "6,6"]}]}), encoding="utf-8")
        spsa_priv_args = self.parser.parse_args([
            "spsa", "--engine", str(self.book), "--rule", "standard", "--no-nnue",
            "--openings", str(std_overlap_spsa), "--iterations", "1", "--pairs-per-iter", "1",
            "--output", str(self.root / "spsa_priv_ov"),
        ])
        with (
            patch.object(mt, "find_private_openings", side_effect=lambda r="freestyle": priv_free_book if r == "freestyle" else None),
            self.assertRaisesRegex(ValueError, "overlaps"),
        ):
            mt.cmd_spsa(spsa_priv_args)

        # (k) R3-P1-3: nnue=None + non-empty nnue_sha256 (contradictory classical/NNUE calibration) MUST FAIL audit & pr-check!
        contra_dir = build_clean_match_dir("free_contra_nnue", mt.DEFAULT_STC_OPENINGS, "stc", rule="freestyle", bin_sequence=[4] * h1_ww_n)
        for fn in ("match_meta.json", "report.json"):
            p = contra_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["nnue"] = None
            d["nnue_sha256"] = "a" * 64
            d["reference_nps"] = mt.REFERENCE_NPS["nnue"]
            p.write_text(json.dumps(d), encoding="utf-8")
        contra_audit = mt.audit_match_dir(contra_dir, expected_book=mt.DEFAULT_STC_OPENINGS)
        self.assertEqual(contra_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in contra_audit["checks"]}["artifact_hashes"], "fail")
        contra_rep = json.loads((contra_dir / "report.json").read_text(encoding="utf-8"))
        self.assertTrue(any("inconsistent nnue" in e for e in mt.gate_configuration(contra_rep, "stc", mt.DEFAULT_STC_OPENINGS)))

        # (l) R3-P1-4: Cand configuring EvalFile without cand_EvalFile_sha256 fails artifact_hashes & blocks determinism_replay!
        eval_dir = build_clean_match_dir("std_unverified_eval", std_stc_book, "stc", rule="standard", mode="nodes", bin_sequence=[4], min_pairs=1, planned_pairs=1)
        for fn in ("match_meta.json", "report.json"):
            p = eval_dir / fn
            d = json.loads(p.read_text(encoding="utf-8"))
            d["cand_options"]["EvalFile"] = str(self.root / "extra_eval.bin")
            p.write_text(json.dumps(d), encoding="utf-8")
        with patch.object(mt, "play_single_game") as eval_replay_spy:
            eval_audit = mt.audit_match_dir(eval_dir, replay=2, expected_book=std_stc_book)
        eval_replay_spy.assert_not_called()
        self.assertEqual(eval_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in eval_audit["checks"]}["artifact_hashes"], "fail")
        self.assertEqual({c["name"]: c["status"] for c in eval_audit["checks"]}["determinism_replay"], "skip")

        # (m) R3-P2-1: Missing seed/elo0 or non-int nodes returns structured FAIL instead of raising KeyError/TypeError!
        for bad_label, mutator in (
            ("missing_seed", lambda d: d.pop("seed", None)),
            ("missing_elo0", lambda d: d.pop("elo0", None)),
            ("str_workers", lambda d: d.__setitem__("workers", "bad")),
        ):
            m_dir = build_clean_match_dir(f"std_{bad_label}", std_stc_book, "stc", rule="standard", mode="nodes", bin_sequence=[4], min_pairs=1, planned_pairs=1)
            rep_p = m_dir / "report.json"
            rep_d = json.loads(rep_p.read_text(encoding="utf-8"))
            mutator(rep_d)
            rep_p.write_text(json.dumps(rep_d), encoding="utf-8")
            m_audit = mt.audit_match_dir(m_dir, expected_book=std_stc_book)
            self.assertEqual(m_audit["status"], "FAIL", (bad_label, m_audit))
        str_nodes_dir = build_clean_match_dir("std_str_nodes", std_stc_book, "stc", rule="standard", mode="nodes", bin_sequence=[4], min_pairs=1, planned_pairs=1)
        gl = json.loads((str_nodes_dir / "games.jsonl").read_text(encoding="utf-8").strip())
        gl["game_cand_black"]["search"][0]["nodes"] = "50"
        (str_nodes_dir / "games.jsonl").write_text(json.dumps(gl) + "\n", encoding="utf-8")
        sn_audit = mt.audit_match_dir(str_nodes_dir, expected_book=std_stc_book)
        self.assertEqual(sn_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in sn_audit["checks"]}["search_budget"], "fail")

        # (n) R3-P2-4: SPSA --fixed-opt rejects reserved resource / weight options (Hash, Threads, NNUEFile).
        for bad_opt in ("Hash=64", "Threads=2", f"NNUEFile={std_w}"):
            spsa_bad = self.parser.parse_args([
                "spsa", "--engine", str(self.book), "--rule", "standard", "--no-nnue",
                "--openings", str(std_stc_book), "--iterations", "1", "--pairs-per-iter", "1",
                "--fixed-opt", bad_opt, "--output", str(self.root / "spsa_bad_opt"),
            ])
            with self.assertRaisesRegex(ValueError, "must not override reserved option"):
                mt.cmd_spsa(spsa_bad)

        # (o) R3-P3-1 & R4-P3-1: Offline match_report_template.html budget & provenance handle missing/[null,null] tc_ms cleanly.
        node_bin = mt.shutil.which("node")
        if node_bin:
            rep_js_probe = r"""
const fs = require('fs');
const html = fs.readFileSync(process.argv[1], 'utf8').replace(/\r\n/g, '\n');
const m = html.match(/const secs =[\s\S]*?const base =[^\n]+;/);
if (!m) throw new Error('missing budget snippet');
const fmt = (v, d=2) => Number(v).toFixed(d);
const check = (M, expBudget, expTc) => {
  const res = new Function('M', 'fmt', m[0] + '\nreturn { budget, tc: fmtTcMs(M.tc_ms) };')(M, fmt);
  if (res.budget !== expBudget || res.tc !== expTc) throw new Error(JSON.stringify({ M, res, expBudget, expTc }));
};
check({ mode: 'clock', tc: '10+0.1', tc_scale: 1.2 }, '棋钟 10+0.1', null);
check({ mode: 'clock', tc: '10+0.1', tc_scale: 1.2, tc_ms: [null, null] }, '棋钟 10+0.1', null);
check({ mode: 'clock', tc: '10+0.1', tc_scale: 1.2, tc_ms: ['oops', 100] }, '棋钟 10+0.1', null);
check({ mode: 'clock', tc: '10+0.1', tc_scale: 1.2, tc_ms: [12000, 120] }, '棋钟 10+0.1（按速度 ×1.200 → 12+0.12s）', '12+0.12s');
console.log('REPORT_TPL_OK');
"""
            res_tpl = subprocess.run([node_bin, "-e", rep_js_probe, str(mt.REPORT_TEMPLATE)], capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(res_tpl.returncode, 0, res_tpl.stderr or res_tpl.stdout)
            self.assertIn("REPORT_TPL_OK", res_tpl.stdout)

        # (h) R2-P2-5: Non-numeric search.depth MUST fail audit_match_dir, and offline template escapes dynamic fields.
        bad_tel_dir = build_clean_match_dir("std_bad_depth", std_stc_book, "stc", rule="standard", bin_sequence=[4], min_pairs=1, planned_pairs=1)
        g_line = json.loads((bad_tel_dir / "games.jsonl").read_text(encoding="utf-8").strip())
        g_line["game_cand_black"]["search"][0]["depth"] = "<b>depth_marker</b>"
        (bad_tel_dir / "games.jsonl").write_text(json.dumps(g_line) + "\n", encoding="utf-8")
        bt_rep = json.loads((bad_tel_dir / "report.json").read_text(encoding="utf-8"))
        bt_rep["games_sha256"] = mt.sha256_file(bad_tel_dir / "games.jsonl")
        (bad_tel_dir / "report.json").write_text(json.dumps(bt_rep), encoding="utf-8")
        bt_audit = mt.audit_match_dir(bad_tel_dir, expected_book=std_stc_book)
        self.assertEqual(bt_audit["status"], "FAIL")
        self.assertEqual({c["name"]: c["status"] for c in bt_audit["checks"]}["search_budget"], "fail")
        tpl_html = mt.REPORT_TEMPLATE.read_text(encoding="utf-8")
        self.assertIn("esc(M.nps_probe.depth", tpl_html)
        self.assertIn("esc(s[0]", tpl_html)

        # (i) P1-6 & R2-P2-1: Unfrozen/small Standard books fail pr-check EVEN WITH --allow-openings!
        pr_args_unfrozen = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD", "--allow-openings", "--stc-report", str(clean_std_stc / "report.json"),
        ])
        stderr_unfrozen = io.StringIO()
        with (
            patch.object(mt, "DEFAULT_STANDARD_STC_OPENINGS", std_stc_book),
            patch.object(mt, "DEFAULT_STANDARD_LTC_OPENINGS", std_ltc_book),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(stderr_unfrozen),
        ):
            self.assertEqual(mt.cmd_pr_check(pr_args_unfrozen), 1)
        self.assertIn("not frozen", stderr_unfrozen.getvalue())
        self.assertIn("< 256 required", stderr_unfrozen.getvalue())

        # Identical STC & LTC Standard books ALSO fail isolation check!
        std_ltc_dup = self.root / "ltc_standard_dup.json"
        std_ltc_dup.write_text(std_stc_book.read_text(encoding="utf-8"), encoding="utf-8")
        pr_args_dup = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD", "--allow-openings", "--stc-report", str(clean_std_stc / "report.json"),
        ])
        stderr_dup = io.StringIO()
        with (
            patch.object(mt, "DEFAULT_STANDARD_STC_OPENINGS", std_stc_book),
            patch.object(mt, "DEFAULT_STANDARD_LTC_OPENINGS", std_ltc_dup),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(stderr_dup),
        ):
            self.assertEqual(mt.cmd_pr_check(pr_args_dup), 1)
        self.assertIn("isolation failed", stderr_dup.getvalue())

        # 5. P3-2: make-private-book --no-nnue overrides --nnue so NNUEFile is never sent.
        seen_priv_opts: list[dict] = []

        class FakePrivEngine(real_uci):
            def __init__(self, binary, timeout=60.0):
                pass

            def configure(self, options):
                seen_priv_opts.append(dict(options))

            def send(self, command):
                pass

            def wait(self, prefix, allow_info_string=False):
                return ["info depth 4 score cp 0 pv 7,7", "bestmove 7,7"]

            def close(self):
                pass

        priv_out = self.root / "priv_out.json"
        priv_args = self.parser.parse_args([
            "make-private-book", "--engine", str(self.book), "--rule", "standard",
            "--nnue", str(std_w), "--no-nnue", "--count", "1", "--pool-size", "4",
            "--workers", "1", "--output", str(priv_out),
        ])
        with patch.object(mt, "UciEngine", FakePrivEngine), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_make_private_book(priv_args), 0)
        self.assertTrue(seen_priv_opts)
        self.assertNotIn("NNUEFile", seen_priv_opts[0])
        self.assertEqual(seen_priv_opts[0].get("Rule"), "standard")

    def test_renju_dual_weight_match_audit_spsa_and_pr_check(self):
        # 1. UciEngine.configure orders Rule BEFORE NNUEBlackFile/NNUEWhiteFile BEFORE other options.
        sent_cmds: list[str] = []

        class RecordingUci(mt.UciEngine):
            def __init__(self):
                pass

            def send(self, command: str) -> None:
                sent_cmds.append(command)

            def wait(self, prefix: str, allow_info_string: bool = False) -> list[str]:
                return [prefix]

        rec_uci = RecordingUci()
        rec_uci.configure({
            "Threads": 1,
            "NNUEWhiteFile": "/w.lz4",
            "Hash": 32,
            "NNUEBlackFile": "/b.lz4",
            "Rule": "renju",
        })
        opt_cmds = [c for c in sent_cmds if c.startswith("setoption name ")]
        rule_idx = next(i for i, c in enumerate(opt_cmds) if "name Rule value renju" in c)
        b_idx = next(i for i, c in enumerate(opt_cmds) if "name NNUEBlackFile value /b.lz4" in c)
        w_idx = next(i for i, c in enumerate(opt_cmds) if "name NNUEWhiteFile value /w.lz4" in c)
        t_idx = next(i for i, c in enumerate(opt_cmds) if "name Threads value 1" in c)
        self.assertLess(rule_idx, b_idx)
        self.assertLess(rule_idx, w_idx)
        self.assertLess(b_idx, t_idx)
        self.assertLess(w_idx, t_idx)

        # 2. Fake dual-weight Renju match + audit_match_dir + report.html + tamper rejection.
        renju_book = self.root / "renju_book.json"
        renju_book.write_text(
            json.dumps({
                "rule": "renju",
                "openings": [
                    {"id": "rj-1", "moves": ["7,7", "7,8", "8,8"]},
                    {"id": "rj-2", "moves": ["7,7", "8,8", "6,7"]},
                ],
            }),
            encoding="utf-8",
        )
        bw = self.root / "renju_b.bin.lz4"
        ww = self.root / "renju_w.bin.lz4"
        bw.write_bytes(b"renju-black-net")
        ww.write_bytes(b"renju-white-net")
        eng = self.root / "fake_renju_eng"
        eng.write_bytes(b"fake-bin")

        seen_configure: list[dict] = []

        class FakeRenjuUci:
            def __init__(self, binary, timeout=60.0):
                self.received_at = 0.0
                self.moves: list[str] = []

            def configure(self, options):
                seen_configure.append(dict(options))

            def send(self, command: str) -> None:
                if command.startswith("position startpos moves "):
                    self.moves = command.split("moves ", 1)[1].split()
                elif command == "position startpos":
                    self.moves = []

            def wait(self, prefix: str, allow_info_string: bool = False) -> list[str]:
                self.received_at = mt.time.monotonic()
                if prefix == "bestmove ":
                    # Deterministic legal Black 5-in-a-row along row 0 / White along row 14.
                    side = len(self.moves) % 2
                    row = 0 if side == 0 else 14
                    used = set(self.moves)
                    for x in range(15):
                        mv = f"{x},{row}"
                        if mv not in used:
                            return [f"info depth 4 score cp 0 nodes 10 pv {mv}", f"bestmove {mv}"]
                    return ["bestmove none"]
                return [prefix]

            def close(self) -> None:
                pass

        match_out = self.root / "renju_match_out"
        match_args = self.parser.parse_args([
            "match", "--preset", "stc", "--rule", "renju",
            "--base", str(eng), "--cand", str(eng),
            "--nnue-black", str(bw), "--nnue-white", str(ww),
            "--openings", str(renju_book), "--mode", "nodes", "--nodes", "100",
            "--max-pairs", "2", "--min-pairs", "2", "--workers", "1",
            "--no-draw-adjudication", "--output", str(match_out),
        ])
        with patch.object(mt, "UciEngine", FakeRenjuUci), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_match(match_args), 0)

        rep = json.loads((match_out / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(rep["rule"], "renju")
        self.assertIsNone(rep["nnue"])
        self.assertIsNone(rep["nnue_sha256"])
        self.assertEqual(rep["nnue_black_sha256"], mt.sha256_file(bw))
        self.assertEqual(rep["nnue_white_sha256"], mt.sha256_file(ww))
        self.assertEqual(rep["base_options"]["Rule"], "renju")
        self.assertEqual(rep["base_options"]["NNUEBlackFile"], str(bw.resolve()))
        self.assertEqual(rep["base_options"]["NNUEWhiteFile"], str(ww.resolve()))
        audit = mt.audit_match_dir(match_out)
        self.assertEqual(audit["status"], "PASS", audit)
        html = (match_out / "report.html").read_text(encoding="utf-8")
        self.assertIn("Renju (黑禁手)", html)
        marker = '<script id="report-data" type="application/json">'
        start = html.index(marker) + len(marker)
        end = html.index("</script>", start)
        embedded = json.loads(html[start:end])
        self.assertEqual(embedded["meta"]["rule"], "renju")
        self.assertEqual(embedded["meta"]["nnue_black_sha256"], mt.sha256_file(bw))
        self.assertEqual(embedded["meta"]["nnue_white_sha256"], mt.sha256_file(ww))

        # Tampering with dual-weight report fields MUST fail audit_match_dir!
        for bad_label, mutate in (
            ("missing_white_sha", lambda d: d.update({"nnue_white_sha256": None})),
            ("mixed_single_and_pair", lambda d: d.update({"nnue_sha256": mt.sha256_file(bw)})),
            ("wrong_black_sha", lambda d: d.update({"nnue_black_sha256": "0" * 64})),
        ):
            t_dir = self.root / f"tamper_{bad_label}"
            shutil.copytree(match_out, t_dir)
            for fname in ("report.json", "match_meta.json"):
                fp = t_dir / fname
                obj = json.loads(fp.read_text(encoding="utf-8"))
                mutate(obj)
                fp.write_text(json.dumps(obj), encoding="utf-8")
            bad_audit = mt.audit_match_dir(t_dir)
            self.assertEqual(bad_audit["status"], "FAIL", (bad_label, bad_audit))

        # 3. play_single_game rejects forbidden Black move in opening BEFORE spawning engines,
        #    and faults immediately if Black plays a forbidden move mid-game.
        forbidden_op = [(2, 7), (0, 0), (3, 7), (0, 2), (4, 7), (0, 4), (6, 7), (0, 6), (7, 7), (0, 8), (5, 7)]
        with self.assertRaisesRegex(ValueError, "Renju forbidden Black move in opening"):
            mt.play_single_game(forbidden_op, eng, eng, {"Rule": "renju"}, {"Rule": "renju"}, "nodes", 10, 0, 5.0, rule="renju")

        class ForbiddenBlackUci(FakeRenjuUci):
            def wait(self, prefix: str, allow_info_string: bool = False) -> list[str]:
                self.received_at = mt.time.monotonic()
                if prefix == "bestmove ":
                    return ["info depth 1 score cp 0 nodes 1 pv 5,7", "bestmove 5,7"]
                return [prefix]

        with patch.object(mt, "UciEngine", ForbiddenBlackUci):
            with self.assertRaisesRegex(RuntimeError, "black played Renju forbidden move"):
                mt.play_single_game(
                    forbidden_op[:-1], eng, eng, {"Rule": "renju"}, {"Rule": "renju"}, "nodes", 10, 0, 5.0, rule="renju"
                )

        # 4. check_bench_evidence enforces dual-weight black/white SHA-256 parity and rejects swapped pairs.
        b_sha, w_sha = mt.sha256_file(bw), mt.sha256_file(ww)
        eng_sha = mt.sha256_file(eng)
        commit_a, commit_b = "a" * 40, "b" * 40
        sample_side = {"nodes": 1000, "nps": 500000, "signature": "0x1", "nnue_info": "yes (AVX2/FMA)", "rule": "renju"}
        base_v = {
            "rule": "renju", "git_rev": commit_a[:8], "git_commit": commit_a,
            "engine_sha256": eng_sha, "engine_bridge_sha256": None, "nnue_static_link": True,
            "engine_isa": "AVX2", "configuration": "Release", "build_settings": {"cc": "g++"},
            "nnue": None, "nnue_sha256": None,
            "nnue_black": str(bw), "nnue_white": str(ww),
            "nnue_black_sha256": b_sha, "nnue_white_sha256": w_sha,
        }
        cand_v = {**base_v, "git_rev": commit_b[:8], "git_commit": commit_b}
        samples = [
            {"round": i, "order": ["base", "cand"] if i % 2 else ["cand", "base"], "base": dict(sample_side), "cand": dict(sample_side)}
            for i in range(1, 10)
        ]
        ab_ok = {
            "rule": "renju", "base_sha256": eng_sha, "cand_sha256": eng_sha,
            "base_bridge_sha256": None, "cand_bridge_sha256": None,
            "nnue": None, "nnue_sha256": None,
            "nnue_black": str(bw), "nnue_white": str(ww),
            "nnue_black_sha256": b_sha, "nnue_white_sha256": w_sha,
            "samples": samples,
            **mt.summarize_bench_pairs(samples),
        }
        self.assertEqual(mt.check_bench_evidence(ab_ok, base_v, cand_v, commit_a, commit_b, False), [])
        cand_swapped = {**cand_v, "nnue_black_sha256": w_sha, "nnue_white_sha256": b_sha}
        errs_swapped = mt.check_bench_evidence(ab_ok, base_v, cand_swapped, commit_a, commit_b, False)
        self.assertTrue(any("weights differ" in e for e in errs_swapped), errs_swapped)

        # 5. R1-P1-01: Legacy pre-PR#118 binary (positional fallback accepts `--nnue-black <internal>` with rc=0)
        #    MUST be rejected by run_builtin_bench_once, measure_concurrent_nps, and cmd_bench_ab!
        legacy_bin = self.root / "legacy_engine_f4a3f21"
        legacy_bin.write_bytes(b"legacy-pre-pr118")
        modern_bin = self.root / "modern_engine_pr118"
        modern_bin.write_bytes(b"modern-pr118")
        bench_ok_txt = (
            "Rule                : standard\n"
            "NNUE enabled        : yes (AVX2/FMA native)\n"
            "Total time (ms)     : 10\n"
            "Nodes searched      : 1000\n"
            "Nodes/second        : 100000\n"
            "Bench signature     : 0x1234abcd\n"
        )

        def fake_bench_subproc(cmd, **kwargs):
            bin_arg = str(cmd[0])
            if "--nnue-black" in cmd and "--nnue-white" not in cmd:
                if "legacy_engine" in bin_arg:
                    # Simulate f4a3f21 positional fallback silently running classical bench (rc=0).
                    return mt.subprocess.CompletedProcess(cmd, 0, stdout="", stderr=bench_ok_txt)
                return mt.subprocess.CompletedProcess(
                    cmd, 1, stdout="", stderr="bench: both --nnue-black and --nnue-white must be specified together\n"
                )
            return mt.subprocess.CompletedProcess(cmd, 0, stdout="", stderr=bench_ok_txt)

        mt._DUAL_NNUE_BENCH_CACHE.clear()
        with patch.object(mt.subprocess, "run", side_effect=fake_bench_subproc):
            with self.assertRaisesRegex(RuntimeError, "does not support dual-weight"):
                mt.run_builtin_bench_once(legacy_bin, depth=1, rule="standard", nnue_black=bw, nnue_white=ww)
            with self.assertRaisesRegex(RuntimeError, "does not support dual-weight"):
                mt.measure_concurrent_nps(legacy_bin, None, 1, depth=1, rule="standard", nnue_black=bw, nnue_white=ww)
            ab_args = self.parser.parse_args([
                "bench-ab", "--base", str(legacy_bin), "--cand", str(modern_bin),
                "--rule", "standard", "--depth", "1", "--rounds", "1",
                "--nnue-black", str(bw), "--nnue-white", str(ww),
            ])
            with self.assertRaisesRegex(RuntimeError, "does not support dual-weight"):
                mt.cmd_bench_ab(ab_args)
            # Modern PR#118+ binary passes capability probe and runs dual-weight bench + NPS probe cleanly.
            res_mod = mt.run_builtin_bench_once(modern_bin, depth=1, rule="standard", nnue_black=bw, nnue_white=ww)
            self.assertEqual(res_mod["nodes"], 1000)
            nps_mod = mt.measure_concurrent_nps(modern_bin, None, 1, depth=1, rule="standard", nnue_black=bw, nnue_white=ww)
            self.assertEqual(nps_mod["median_nps"], 100000)

        # 6. T-03: Actually exercise cmd_spsa & cmd_pr_check with dual-weight Renju config!
        class FakeSpsaUci(FakeRenjuUci):
            def __init__(self, binary, timeout=60.0):
                super().__init__(binary, timeout=timeout)
                self._lines = mt.queue.Queue()

            def send(self, command: str) -> None:
                if command == "tuneparams":
                    payload = json.dumps([
                        {"name": "RazorBase", "default": 43, "min": 0, "max": 500, "step": 12, "category": "pruning"}
                    ])
                    self._lines.put((payload, mt.time.monotonic()))
                    return
                super().send(command)

        spsa_out = self.root / "renju_spsa_out"
        spsa_args = self.parser.parse_args([
            "spsa", "--engine", str(eng), "--rule", "renju",
            "--nnue-black", str(bw), "--nnue-white", str(ww),
            "--openings", str(renju_book), "--category", "pruning",
            "--mode", "nodes", "--nodes", "100", "--iterations", "1", "--pairs-per-iter", "1",
            "--workers", "1", "--no-draw-adjudication", "--output", str(spsa_out),
        ])
        with patch.object(mt, "UciEngine", FakeSpsaUci), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_spsa(spsa_args), 0)
        spsa_summary = json.loads((spsa_out / "best_params.json").read_text(encoding="utf-8"))
        self.assertEqual(spsa_summary["rule"], "renju")
        self.assertEqual(spsa_summary["nnue_black"], str(bw.resolve()))
        self.assertEqual(spsa_summary["nnue_white"], str(ww.resolve()))
        self.assertIn("--rule renju", spsa_summary["validate_ltc_command"])
        self.assertIn("--nnue-black", spsa_summary["validate_ltc_command"])
        self.assertIn("--nnue-white", spsa_summary["validate_ltc_command"])

        # cmd_pr_check rejects a Renju match report when frozen official Renju books do not exist yet.
        pr_args = self.parser.parse_args([
            "pr-check", "--base-ref", "HEAD", "--stc-report", str(match_out / "report.json"),
        ])
        pr_err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(pr_err):
            self.assertEqual(mt.cmd_pr_check(pr_args), 1)
        self.assertTrue(pr_err.getvalue().strip())

    def test_win_adjudication_step_rejudge_audit_and_gate(self):
        # 1. Normalization & CLI resolution validation
        self.assertIsNone(mt.normalize_win_adjudication(None))
        self.assertEqual(mt.normalize_win_adjudication(dict(mt.DEFAULT_WIN_ADJUDICATION)), mt.DEFAULT_WIN_ADJUDICATION)
        for bad in (
            "invalid",
            {**mt.DEFAULT_WIN_ADJUDICATION, "extra": 1},
            {"min_ply": 20, "consec_plies": 6, "min_cp": 1000},  # missing mate_consec_plies
            {**mt.DEFAULT_WIN_ADJUDICATION, "min_ply": 0},
            {**mt.DEFAULT_WIN_ADJUDICATION, "min_ply": 225},
            {**mt.DEFAULT_WIN_ADJUDICATION, "min_ply": True},
            {**mt.DEFAULT_WIN_ADJUDICATION, "consec_plies": 0},
            {**mt.DEFAULT_WIN_ADJUDICATION, "min_cp": 99},
            {**mt.DEFAULT_WIN_ADJUDICATION, "min_cp": mt.MATE_SCORE_THRESHOLD},
            {**mt.DEFAULT_WIN_ADJUDICATION, "mate_consec_plies": -1},
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                mt.normalize_win_adjudication(bad)

        args_def = self.parser.parse_args(["match", "--base", sys.executable])
        self.assertEqual(mt.resolve_win_adjudication(args_def), mt.DEFAULT_WIN_ADJUDICATION)
        args_off = self.parser.parse_args(["match", "--base", sys.executable, "--no-win-adjudication"])
        self.assertIsNone(mt.resolve_win_adjudication(args_off))
        self.assertIn("disabled", mt.format_win_adjudication(None))
        self.assertIn("proven mate", mt.format_win_adjudication(mt.DEFAULT_WIN_ADJUDICATION))

        # 2. Step logic: two-sided confirmation, bound safety, winner flip, mate shortcut, ply-225 guard
        win_adj = {"min_ply": 6, "consec_plies": 4, "min_cp": 1000, "mate_consec_plies": 2}
        # Unconfirmed bounds (+1200 upperbound, -1200 lowerbound) must NOT advance streak.
        ws, sr, mr, end = mt.step_win_adjudication(10, "black", 1200, "u", "black", 3, 0, win_adj)
        self.assertEqual((ws, sr, mr, end), (None, 0, 0, None))
        ws, sr, mr, end = mt.step_win_adjudication(10, "white", -1200, "l", "black", 3, 0, win_adj)
        self.assertEqual((ws, sr, mr, end), (None, 0, 0, None))
        # Confirmed bounds (+1200 lowerbound, -1200 upperbound) DO advance streak.
        ws, sr, mr, end = mt.step_win_adjudication(10, "black", 1200, "l", "black", 2, 0, win_adj)
        self.assertEqual((ws, sr, mr, end), ("black", 3, 0, None))
        ws, sr, mr, end = mt.step_win_adjudication(11, "white", -1200, "u", ws, sr, mr, win_adj)
        self.assertEqual((ws, sr, mr, end), ("black", 4, 0, "win_adjudicated_score"))
        # Single-sided mate hallucination followed by non-mate resets streak cleanly.
        ws, sr, mr, end = mt.step_win_adjudication(4, "black", 31990, None, None, 0, 0, win_adj)
        self.assertEqual((ws, sr, mr, end), ("black", 1, 1, None))
        ws, sr, mr, end = mt.step_win_adjudication(5, "white", 50, None, ws, sr, mr, win_adj)
        self.assertEqual((ws, sr, mr, end), (None, 0, 0, None))
        # Full board (ply 225) never adjudicates a win.
        self.assertEqual(
            mt.step_win_adjudication(225, "black", 31999, None, "black", 5, 1, win_adj),
            (None, 0, 0, None),
        )

        # 3. rejudge_game simulation: valid score win, valid mate win, priority over draw cap, forgery rejection
        moves10 = ["0,0", "14,14", "0,2", "14,12", "0,4", "14,10", "0,6", "14,8", "0,8", "14,6"]

        def mk_search(mvs, scores_bounds):
            return [{"score": sc, "bound": bd, "pv": [mv]} for mv, (sc, bd) in zip(mvs, scores_bounds)]

        # Black wins on even ply 6 via 4 consecutive plies (plies 3..6: B+1100, W-1100, B+1200 l, W-1300 u)
        sb_score = [(10, None), (-10, None), (1100, None), (-1100, None), (1200, "l"), (-1300, "u")]
        g_score = {
            "end": "win_adjudicated_score",
            "winner": "black",
            "opening_plies": 0,
            "plies": 6,
            "moves": moves10[:6],
            "search": mk_search(moves10[:6], sb_score),
        }
        self.assertEqual(mt.rejudge_game(g_score, [], draw_adj=None, win_adj=win_adj), ("black", []))

        # Priority over draw_adjudicated_ply on the exact same ply (max_ply=6 without grace)
        draw_cap6 = {"min_ply": 2, "consec_plies": 8, "max_cp": 20, "max_ply": 6}
        self.assertEqual(mt.rejudge_game(g_score, [], draw_adj=draw_cap6, win_adj=win_adj), ("black", []))

        # White wins via 2-ply proven mate even before min_ply (plies 3..4: B-31989, W+31990)
        sb_mate = [(0, None), (0, None), (-31989, None), (31990, None)]
        g_mate = {
            "end": "win_adjudicated_mate",
            "winner": "white",
            "opening_plies": 0,
            "plies": 4,
            "moves": moves10[:4],
            "search": mk_search(moves10[:4], sb_mate),
        }
        self.assertEqual(mt.rejudge_game(g_mate, [], draw_adj=None, win_adj=win_adj), ("white", []))

        # Reject forged winner, disabled win_adj, or game continuing past trigger
        _, probs_wrong_w = mt.rejudge_game({**g_mate, "winner": "black"}, [], draw_adj=None, win_adj=win_adj)
        self.assertTrue(any("logged winner" in p for p in probs_wrong_w), probs_wrong_w)

        _, probs_disabled = mt.rejudge_game(g_mate, [], draw_adj=None, win_adj=None)
        self.assertTrue(any("win adjudication is disabled" in p for p in probs_disabled), probs_disabled)

        g_cont = {
            "end": "win_adjudicated_score",
            "winner": "white",
            "opening_plies": 0,
            "plies": 6,
            "moves": moves10[:6],
            "search": mk_search(moves10[:6], sb_mate + [(-31991, None), (31992, None)]),
        }
        _, probs_cont = mt.rejudge_game(g_cont, [], draw_adj=None, win_adj=win_adj)
        self.assertTrue(any("win adjudication (win_adjudicated_mate) triggered" in p for p in probs_cont), probs_cont)

        # 4. gate_configuration accepts None / DEFAULT_WIN_ADJUDICATION and rejects custom win_adjudication
        base_rep = {
            "schema": "momoku-sprt-match-v3",
            "preset": "stc",
            "rule": "freestyle",
            "mode": "clock",
            "tc": mt.PRESETS["stc"]["tc"],
            "elo0": mt.PRESETS["stc"]["elo0"],
            "elo1": mt.PRESETS["stc"]["elo1"],
            "alpha": mt.PRESETS["stc"]["alpha"],
            "beta": mt.PRESETS["stc"]["beta"],
            "min_pairs": 1,
            "planned_pairs": 100,
            "workers": 1,
            "hash_mb": 32,
            "base_sha256": "a" * 64,
            "cand_sha256": "b" * 64,
            "openings_sha256": mt.sha256_file(mt.DEFAULT_STC_OPENINGS),
            "nnue": None,
            "nnue_sha256": None,
            "base_options": {"Threads": 1, "Hash": 32},
            "cand_options": {"Threads": 1, "Hash": 32},
            "draw_adjudication": mt.DEFAULT_DRAW_ADJUDICATION,
            "win_adjudication": mt.DEFAULT_WIN_ADJUDICATION,
            "nps_probe": {"median_nps": 100000, "concurrency": 1, "depth": 10},
            "reference_nps": mt.REFERENCE_NPS["classical"],
            "tc_scale": 1.0,
            "time_forfeits": 0,
            "run_errors": [],
            "sprt": {"status": "H1_ACCEPTED", "pairs": 100},
        }
        errs_std = mt.gate_configuration(base_rep, "stc", mt.DEFAULT_STC_OPENINGS, expected_rule="freestyle")
        self.assertFalse(any("win adjudication" in e for e in errs_std), errs_std)
        errs_none = mt.gate_configuration(
            {**base_rep, "win_adjudication": None}, "stc", mt.DEFAULT_STC_OPENINGS, expected_rule="freestyle"
        )
        self.assertFalse(any("win adjudication" in e for e in errs_none), errs_none)
        errs_custom = mt.gate_configuration(
            {**base_rep, "win_adjudication": {**mt.DEFAULT_WIN_ADJUDICATION, "min_cp": 500}},
            "stc",
            mt.DEFAULT_STC_OPENINGS,
            expected_rule="freestyle",
        )
        self.assertTrue(any("non-standard win adjudication" in e for e in errs_custom), errs_custom)

        # 5. R1-P1-01: Determinism replay MUST reject identical moves + identical win_adjudicated_* end
        #    when the replayed winner is opposite (for both score and mate win adjudication).
        for end_kind, sb_seq, logged_winner, replayed_winner in (
            (
                "win_adjudicated_score",
                [(10, None), (-10, None), (1100, None), (-1100, None), (1200, None), (-1200, None)],
                "black",
                "white",
            ),
            (
                "win_adjudicated_mate",
                [(0, None), (0, None), (-31989, None), (31990, None)],
                "white",
                "black",
            ),
        ):
            with self.subTest(replay_end=end_kind):
                mvs = moves10[: len(sb_seq)]
                rec_game = {
                    "winner": logged_winner,
                    "end": end_kind,
                    "forfeit": None,
                    "plies": len(mvs),
                    "opening_plies": 0,
                    "moves": mvs,
                    "search": [
                        {"depth": 4, "seldepth": 6, "score": sc, "bound": bd, "nodes": 50, "ms": 1.0, "pv": [mv], "clock": None}
                        for mv, (sc, bd) in zip(mvs, sb_seq)
                    ],
                }
                def fake_pair(idx, op, *a, _g=rec_game, **kw):
                    p1 = mt.cand_points(_g, "black")
                    p2 = mt.cand_points(_g, "white")
                    return {
                        "pair_idx": idx,
                        "opening_id": op["id"],
                        "opening_moves": op["moves"],
                        "pair_bin": p1 + p2,
                        "cand_wins": int(p1 == 2) + int(p2 == 2),
                        "draws": int(p1 == 1) + int(p2 == 1),
                        "cand_losses": int(p1 == 0) + int(p2 == 0),
                        "game_cand_black": dict(_g),
                        "game_cand_white": dict(_g),
                    }

                book_empty = self.root / f"win_replay_book_{end_kind}.json"
                book_empty.write_text(json.dumps({"openings": [{"id": "op0", "moves": []}]}), encoding="utf-8")
                out_dir = self.root / f"win_replay_{end_kind}"
                m_args = self.parser.parse_args([
                    "match", "--base", str(self.book), "--cand", str(self.book),
                    "--openings", str(book_empty), "--mode", "nodes", "--nodes", "100",
                    "--no-nnue", "--max-pairs", "1", "--min-pairs", "1", "--workers", "1",
                    "--no-draw-adjudication", "--win-min-ply", "6", "--win-consec-plies", "4",
                    "--win-min-cp", "1000", "--win-mate-consec-plies", "2",
                    "--output", str(out_dir),
                ])
                with patch.object(mt, "play_opening_pair", side_effect=fake_pair), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(mt.cmd_match(m_args), 0)
                with patch.object(mt, "_replay_one", return_value=(mvs, end_kind, replayed_winner)):
                    aud_flip = mt.audit_match_dir(out_dir, replay=2, replay_workers=1)
                self.assertEqual(aud_flip["status"], "FAIL")
                rep_chk = next(c for c in aud_flip["checks"] if c["name"] == "determinism_replay")
                self.assertEqual(rep_chk["status"], "fail")
                self.assertIn(f"logged winner {logged_winner!r}, replayed {replayed_winner!r}", rep_chk["detail"])

                # R1-P2-02: Invalid win_adjudication config skips determinism_replay without invoking _replay_one.
                bad_dir = self.root / f"win_bad_cfg_{end_kind}"
                bad_dir.mkdir(exist_ok=True)
                for fn in ("match_meta.json", "report.json", "games.jsonl"):
                    data = (out_dir / fn).read_text(encoding="utf-8")
                    if fn.endswith(".json"):
                        obj = json.loads(data)
                        obj["win_adjudication"] = {**win_adj, "min_cp": True}
                        data = json.dumps(obj)
                    (bad_dir / fn).write_text(data, encoding="utf-8")
                with patch.object(mt, "_replay_one", side_effect=AssertionError("must not replay invalid win config")):
                    aud_bad = mt.audit_match_dir(bad_dir, replay=2, replay_workers=1)
                self.assertEqual(aud_bad["status"], "FAIL")
                rep_skip = next(c for c in aud_bad["checks"] if c["name"] == "determinism_replay")
                self.assertEqual(rep_skip["status"], "skip")
                self.assertIn("invalid win_adjudication config", rep_skip["detail"])

    def test_spsa_group_selection_and_scope_guards(self) -> None:
        """Local cmd_spsa supports --group and refuses fixed or wrong-mode scoped parameters."""
        book = self.root / "spsa_group_openings.json"
        book.write_text(json.dumps({"openings": [{"id": "g0", "moves": ["7,7", "7,8"]}]}), encoding="utf-8")
        fake_catalog = [
            {"name": "PolicyPruneBias", "default": 372, "min": 0, "max": 600, "step": 20, "category": "pruning", "group": "policy_lmr", "scope": "nnue"},
            {"name": "PolicySelfWeight", "default": 83, "min": 0, "max": 400, "step": 10, "category": "ordering", "group": "classical", "scope": "classical"},
            {"name": "MoveOverhead", "default": 10, "min": 0, "max": 500, "step": 5, "category": "time", "group": "fixed", "scope": "fixed"},
            {"name": "TimeMovesToGo", "default": 20, "min": 6, "max": 60, "step": 2, "category": "time", "group": "time", "scope": "clock"},
            {"name": "RazorBase", "default": 43, "min": 0, "max": 500, "step": 12, "category": "pruning", "group": "forward_pruning", "scope": "shared"},
        ]
        # Fixed param, clock-only group, empty --group ",", NNUE-only group under --no-nnue, and legacy missing-meta --group all fail fast.
        for bad_flags in (
            ["--params", "MoveOverhead"],
            ["--group", "time"],
            ["--category", "time"],
            ["--group", ","],
            ["--group", "policy_lmr"],
        ):
            args_bad = self.parser.parse_args([
                "spsa", "--engine", sys.executable, "--no-nnue", "--openings", str(book),
                *bad_flags, "--iterations", "1", "--pairs-per-iter", "1",
                "--workers", "1", "--output", str(self.root / "spsa_bad_err"),
            ])
            with self.subTest(bad_flags=bad_flags), patch.object(mt, "query_tuneparams", return_value=fake_catalog), self.assertRaises(ValueError):
                mt.cmd_spsa(args_bad)

        legacy_catalog = [{"name": "RazorBase", "default": 43, "min": 0, "max": 500, "step": 12, "category": "pruning"}]
        args_legacy = self.parser.parse_args([
            "spsa", "--engine", sys.executable, "--no-nnue", "--openings", str(book),
            "--group", "forward_pruning", "--iterations", "1", "--pairs-per-iter", "1",
            "--workers", "1", "--output", str(self.root / "spsa_legacy_err"),
        ])
        with patch.object(mt, "query_tuneparams", return_value=legacy_catalog), self.assertRaises(ValueError):
            mt.cmd_spsa(args_legacy)

        # Eligible shared group runs cleanly under --no-nnue and tunes only that group.
        out_ok = self.root / "spsa_group_ok"
        args_ok = self.parser.parse_args([
            "spsa", "--engine", sys.executable, "--no-nnue", "--openings", str(book),
            "--group", "forward_pruning", "--iterations", "1", "--pairs-per-iter", "1",
            "--workers", "1", "--output", str(out_ok),
        ])
        with patch.object(mt, "query_tuneparams", return_value=fake_catalog), \
             patch.object(mt, "play_opening_pair", side_effect=winning_pair), \
             contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(mt.cmd_spsa(args_ok), 0)
        summary = json.loads((out_ok / "best_params.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(summary["best_params"].keys()), ["RazorBase"])
