# SPDX-License-Identifier: GPL-3.0-only
"""Drive the engine through its real pipes; every search must emit exactly one reply."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


class WeightLoadError(AssertionError):
    pass


def check(engine, weight=None):
    with subprocess.Popen([engine], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc:
        def send(command):
            proc.stdin.write((command + "\n").encode())

        def receive(prefix, *, setting_weight=False):
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(prefix):
                    return line
                if line.startswith(b"info string ") and prefix != b"uciok":
                    if setting_weight:
                        raise WeightLoadError(line.decode(errors="replace").strip())
                    raise AssertionError(f"unexpected engine diagnostic: {line!r}")
                if line.startswith(b"bestmove "):
                    raise AssertionError(f"unexpected engine reply: {line!r}")
            raise AssertionError(f"EOF waiting for {prefix!r}")

        try:
            send("uci")
            uci_lines = []
            for line in iter(proc.stdout.readline, b""):
                uci_lines.append(line.decode(errors="replace").strip())
                if line.startswith(b"uciok"):
                    break
            else:
                raise AssertionError("EOF waiting for b'uciok'")
            if "option name Rule type combo default freestyle var freestyle var standard var renju" not in uci_lines:
                raise AssertionError(f"missing Rule combo option in uci output: {uci_lines!r}")
            if "option name nodestime type spin default 0 min 0 max 10000" not in uci_lines:
                raise AssertionError(f"missing nodestime spin option in uci output: {uci_lines!r}")
            if "option name NNUEBlackFile type string default <internal>" not in uci_lines:
                raise AssertionError(f"missing NNUEBlackFile option in uci output: {uci_lines!r}")
            if "option name NNUEWhiteFile type string default <internal>" not in uci_lines:
                raise AssertionError(f"missing NNUEWhiteFile option in uci output: {uci_lines!r}")

            send("setoption name Rule value standard")
            send("setoption name Threads value 1")
            send("setoption name Hash value 32")
            send("isready")
            receive(b"readyok")

            # Standard rule tactical smoke: play unique exact-5 (7,10) instead of 6-in-a-row overline (8,7).
            send("position startpos moves 5,7 7,5 6,7 0,1 7,7 0,3 9,7 14,0 10,7 14,2 7,6 14,4 7,8 0,6 7,9 0,8")
            send("go depth 4")
            if receive(b"bestmove ").strip() != b"bestmove 7,10":
                raise AssertionError("Standard rule must play exact-5 (7,10) over 6-in-a-row overline (8,7)")

            # Renju rule tactical smoke: Black picks exact-5 (7,10) over forbidden overline (8,7),
            # while White wins with 6-in-a-row overline (8,7).
            send("setoption name Rule value renju")
            send("isready")
            receive(b"readyok")
            send("position startpos moves 5,7 7,5 6,7 0,1 7,7 0,3 9,7 14,0 10,7 14,2 7,6 14,4 7,8 0,6 7,9 0,8")
            send("go depth 4")
            if receive(b"bestmove ").strip() != b"bestmove 7,10":
                raise AssertionError("Renju Black must play exact-5 (7,10) over forbidden overline (8,7)")
            send("position startpos moves 0,0 5,7 0,2 6,7 0,4 7,7 0,6 9,7 0,8 10,7 14,0")
            send("go depth 4")
            if receive(b"bestmove ").strip() != b"bestmove 8,7":
                raise AssertionError("Renju White must win with 6-in-a-row overline (8,7)")

            send("setoption name Rule value freestyle")
            send("isready")
            receive(b"readyok")

            # Unknown rules must report an error diagnostic without corrupting the session.
            send("setoption name Rule value caro")
            send("isready")
            seen_rule_error = False
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info string "):
                    seen_rule_error = True
                elif line.startswith(b"readyok"):
                    break
            if not seen_rule_error:
                raise AssertionError("expected diagnostic info string for unknown Rule=caro")

            if weight:
                send("setoption name NNUEHugePages value off")
                send("isready")
                receive(b"readyok")
                send("setoption name NNUEFile value " + weight)
                send("isready")
                receive(b"readyok", setting_weight=True)
                send("position startpos moves 7,7 8,8 6,7")
                send("go nodes 200")
                if receive(b"bestmove ").strip() == b"bestmove none":
                    raise AssertionError("no move with NNUEHugePages=off")
                # Switching to Standard must auto-unload incompatible Freestyle NNUE (eval reports nnue 0).
                send("setoption name Rule value standard")
                send("isready")
                receive(b"readyok")
                send("eval")
                std_eval_line = receive(b"info eval ").decode()
                if not std_eval_line.strip().endswith("nnue 0"):
                    raise AssertionError(f"switching from Freestyle NNUE to Standard must drop incompatible weight: {std_eval_line!r}")
                send("setoption name Rule value freestyle")
                send("isready")
                receive(b"readyok")
                # Verify two-slot NNUEBlackFile / NNUEWhiteFile loading roundtrip.
                send("setoption name NNUEBlackFile value " + weight)
                send("setoption name NNUEWhiteFile value " + weight)
                send("isready")
                receive(b"readyok", setting_weight=True)
                send("position startpos moves 7,7 8,8 6,7")
                send("go nodes 200")
                if receive(b"bestmove ").strip() == b"bestmove none":
                    raise AssertionError("no move after NNUEBlackFile + NNUEWhiteFile load")
                send("setoption name NNUEHugePages value on")
                send("isready")
                receive(b"readyok")
                send("position startpos moves 7,7 8,8 6,7")
                send("go nodes 200")
                if receive(b"bestmove ").strip() == b"bestmove none":
                    raise AssertionError("no move with NNUEHugePages=on")
                send("setoption name NNUEHugePages value auto")
                send("isready")
                receive(b"readyok")
            for _ in range(80):
                send("position startpos moves 7,7 8,8 6,7")
                send("go movetime 80")
                if receive(b"bestmove ").strip() == b"bestmove none":
                    raise AssertionError("no move from a nonterminal position")

            # Swap1 UCI protocol checks: ply-0 balance point, one-shot `go ... swapable`, and restore.
            send("setoption name Swap1 value true")
            send("isready")
            receive(b"readyok")
            send("position startpos")
            send("go depth 1")
            if receive(b"bestmove ").strip() != b"bestmove 7,1":
                raise AssertionError("Swap1 opening must return bestmove 7,1")
            send("position startpos moves 7,7")
            send("go nodes 600")
            reply_no_swap = receive(b"bestmove ").strip()
            if reply_no_swap in (b"bestmove none", b"bestmove swap"):
                raise AssertionError(f"unexpected reply without swapable: {reply_no_swap!r}")
            send("position startpos moves 0,0")
            send("go infinite swapable")
            send("stop")
            reply_zero = receive(b"bestmove ").strip()
            if reply_zero in (b"bestmove none", b"bestmove swap"):
                raise AssertionError(f"immediate stop on 0,0 must not swap: {reply_zero!r}")
            send("position startpos moves 0,0 7,7 4,4")
            send("go nodes 600")
            if receive(b"bestmove ").strip() in (b"bestmove none", b"bestmove swap"):
                raise AssertionError("wide Swap1 history returned invalid reply")
            send("position startpos moves 4,4 7,7 0,0")
            send("go nodes 600")
            if receive(b"bestmove ").strip() in (b"bestmove none", b"bestmove swap"):
                raise AssertionError("narrow Swap1 history returned invalid reply")
            if weight:
                send("position startpos moves 7,7")
                send("go nodes 1500 swapable")
                if receive(b"bestmove ").strip() != b"bestmove swap":
                    raise AssertionError("Swap1 NNUE must swap against center (7,7) when swapable")
                send("position startpos moves 0,0")
                send("go nodes 2500 swapable")
                reply_corner = receive(b"bestmove ").strip()
                if reply_corner in (b"bestmove none", b"bestmove swap"):
                    raise AssertionError(f"Swap1 NNUE must refute corner (0,0) instead of swapping: {reply_corner!r}")
            send("setoption name Swap1 value false")
            send("isready")
            receive(b"readyok")
            send("position startpos")
            send("go depth 1")
            if receive(b"bestmove ").strip() != b"bestmove 7,7":
                raise AssertionError("Disabling Swap1 must restore center opening 7,7")
            if weight:
                # Border candidate expansion must remain active with Swap1 disabled (7,1 -> 7,4).
                send("ucinewgame")
                send("isready")
                receive(b"readyok")
                send("position startpos moves 7,1")
                send("go depth 12")
                reply_border = receive(b"bestmove ").strip()
                if reply_border != b"bestmove 7,4":
                    raise AssertionError(
                        f"Non-Swap1 NNUE search against border opening (7,1) must find (7,4), got {reply_border!r}"
                    )

            # Analysis protocol extensions: MultiPV info lines, static eval/WDL, and policy distribution.
            send("position startpos moves 7,7 8,8 6,7")
            send("eval")
            eval_line = receive(b"info eval ").decode()
            expected_nnue_flag = " nnue 1" if weight else " nnue 0"
            if " wdl " not in eval_line or not eval_line.strip().endswith(expected_nnue_flag.strip()):
                raise AssertionError(f"unexpected eval reply: {eval_line!r}")
            send("policy")
            policy_line = receive(b"info policy ").decode()
            if (f"nnue {1 if weight else 0} ") not in policy_line or ":" not in policy_line:
                raise AssertionError(f"unexpected policy reply: {policy_line!r}")
            if not weight:
                # Classical policy must apply the same border-opening candidate expansion as Engine::go().
                send("position startpos moves 0,0")
                send("policy")
                corner_policy = receive(b"info policy ").decode()
                corner_moves = {tok.split(":", 1)[0] for tok in corner_policy.split()[4:] if ":" in tok}
                if "7,7" not in corner_moves or "4,4" not in corner_moves:
                    raise AssertionError(
                        f"classical policy on corner opening (0,0) missed expanded border candidates: {corner_policy!r}"
                    )
                send("position startpos moves 7,1")
                send("policy")
                edge_policy = receive(b"info policy ").decode()
                edge_moves = {tok.split(":", 1)[0] for tok in edge_policy.split()[4:] if ":" in tok}
                if "7,4" not in edge_moves:
                    raise AssertionError(
                        f"classical policy on edge opening (7,1) missed expanded border candidate 7,4: {edge_policy!r}"
                    )
                send("position startpos moves 7,7 8,8 6,7")
            send("setoption name MultiPV value 3")
            send("isready")
            receive(b"readyok")
            send("go depth 4")
            seen_mpv = set()
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info depth "):
                    tokens = line.decode().split()
                    if "multipv" in tokens:
                        seen_mpv.add(int(tokens[tokens.index("multipv") + 1]))
                elif line.startswith(b"bestmove "):
                    break
            if not {1, 2}.issubset(seen_mpv):
                raise AssertionError(f"expected multipv 1 and 2 in search output, got {sorted(seen_mpv)}")
            send("setoption name MultiPV value 1")
            send("isready")
            receive(b"readyok")

            # nodestime UCI option validation and deterministic virtual-clock search.
            send("setoption name nodestime value 10001")
            send("isready")
            seen_nt_err = False
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info string "):
                    seen_nt_err = True
                elif line.startswith(b"readyok"):
                    break
            if not seen_nt_err:
                raise AssertionError("expected diagnostic info string for out-of-range nodestime=10001")
            send("setoption name nodestime value 50")
            send("isready")
            receive(b"readyok")
            nt_runs = []
            for _ in range(2):
                send("ucinewgame")
                send("isready")
                receive(b"readyok")
                send("position startpos moves 7,7 8,8 6,7 7,8")
                send("go btime 800 wtime 800 binc 10 winc 10")
                last_nodes = None
                bm_line = None
                for line in iter(proc.stdout.readline, b""):
                    text = line.decode(errors="replace").strip()
                    if text.startswith("info nodes "):
                        last_nodes = int(text.split()[2])
                    elif text.startswith("bestmove "):
                        bm_line = text
                        break
                    elif text.startswith("info string "):
                        raise AssertionError(f"unexpected engine diagnostic under nodestime: {text!r}")
                if bm_line is None or bm_line == "bestmove none" or not last_nodes or last_nodes <= 0:
                    raise AssertionError(f"invalid nodestime search output: bm={bm_line!r}, nodes={last_nodes!r}")
                nt_runs.append((bm_line, last_nodes))
            if nt_runs[0] != nt_runs[1]:
                raise AssertionError(f"nodestime searches must be deterministic across fresh runs: {nt_runs!r}")
            send("setoption name nodestime value 0")
            send("isready")
            receive(b"readyok")

            # Single forced defense: cold clock omits score cp; depth search goes deep & warms TT; warm clock reuses TT score.
            send("ucinewgame")
            send("isready")
            receive(b"readyok")
            send("position startpos moves 0,7 14,0 1,7 14,1 2,7 14,2 3,7")
            send("go btime 60000 wtime 60000 binc 500 winc 500")
            cold_infos = []
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info depth "):
                    cold_infos.append(line.decode().strip())
                elif line.startswith(b"bestmove "):
                    if line.strip() != b"bestmove 4,7":
                        raise AssertionError(f"expected bestmove 4,7 on forced defense, got {line!r}")
                    break
            if not cold_infos or " score " in cold_infos[-1] or not cold_infos[-1].startswith("info depth 0 "):
                raise AssertionError(f"cold clock forced defense must emit scoreless depth 0 info, got {cold_infos!r}")

            send("go depth 5")
            deep_infos = []
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info depth "):
                    deep_infos.append(line.decode().strip())
                elif line.startswith(b"bestmove "):
                    if line.strip() != b"bestmove 4,7":
                        raise AssertionError(f"expected bestmove 4,7 on depth 5 forced defense, got {line!r}")
                    break
            if not any(ln.startswith("info depth 5 ") and " score cp " in ln for ln in deep_infos):
                raise AssertionError(f"depth 5 forced defense must search to depth 5 with score, got {deep_infos!r}")

            send("go btime 60000 wtime 60000 binc 500 winc 500")
            warm_infos = []
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(b"info depth "):
                    warm_infos.append(line.decode().strip())
                elif line.startswith(b"bestmove "):
                    if line.strip() != b"bestmove 4,7":
                        raise AssertionError(f"expected bestmove 4,7 on warm clock forced defense, got {line!r}")
                    break
            if not warm_infos or " score cp " not in warm_infos[-1] or " nodes 0 " not in warm_infos[-1]:
                raise AssertionError(f"warm clock forced defense must reuse TT score at 0 nodes, got {warm_infos!r}")

            # This command waits for the last search before acknowledging isready.
            # A duplicate consumed above otherwise masquerades as the next reply.
            send("ucinewgame")
            send("isready")
            receive(b"readyok")
            send("quit")
            for line in proc.stdout:
                if line.startswith(b"bestmove "):
                    raise AssertionError(f"extra reply at shutdown: {line!r}")
            if proc.wait() != 0:
                raise AssertionError(f"engine exit {proc.returncode}")
        finally:
            if proc.poll() is None:
                proc.kill()



def _read_linux_thp_kb(pid):
    if sys.platform != "linux":
        return None
    try:
        enabled = Path("/sys/kernel/mm/transparent_hugepage/enabled").read_text()
    except OSError:
        return None
    if "[madvise]" not in enabled:
        return None
    try:
        for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines():
            if line.startswith("AnonHugePages:"):
                return int(line.split()[1])
    except OSError:
        return None
    return None


def check_hugepages_regressions(engine, weight):
    # Regression 1: toggling NNUEHugePages after moving/removing the weight file on disk
    # must reallocate from the in-memory weights instead of reopening the path and aborting.
    with tempfile.TemporaryDirectory() as directory:
        copied = Path(directory) / "moved-weight.lz4"
        shutil.copyfile(weight, copied)
        with subprocess.Popen([engine], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc:
            def send(command):
                proc.stdin.write((command + "\n").encode())

            def receive(prefix):
                for line in iter(proc.stdout.readline, b""):
                    if line.startswith(prefix):
                        return line
                raise AssertionError(f"EOF waiting for {prefix!r}")

            try:
                send("uci")
                receive(b"uciok")
                send("setoption name Hash value 16")
                send("setoption name Threads value 1")
                send("setoption name NNUEFile value " + str(copied))
                send("isready")
                receive(b"readyok")
                send("position startpos moves 7,7 8,8 6,7")
                send("go depth 6")
                baseline_move = receive(b"bestmove ").strip()
                if baseline_move == b"bestmove none":
                    raise AssertionError("no move before removing weight file")

                copied.unlink()
                for mode in ("off", "on", "auto"):
                    send("setoption name NNUEHugePages value " + mode)
                    send("isready")
                    receive(b"readyok")
                    send("position startpos moves 7,7 8,8 6,7")
                    send("go depth 6")
                    move = receive(b"bestmove ").strip()
                    if move != baseline_move:
                        raise AssertionError(
                            f"move mismatch after deleting weight and setting NNUEHugePages={mode}: "
                            f"{move!r} != {baseline_move!r}"
                        )
                send("quit")
                if proc.wait() != 0:
                    raise AssertionError(f"engine exit {proc.returncode} after moved-weight toggle")
            finally:
                if proc.poll() is None:
                    proc.kill()

    # Regression 2: a failed interactive `bench` must restore the parent engine's thread count
    # so Threads=16 under NNUEHugePages=auto does not fall back to single-thread evaluator THP.
    with tempfile.TemporaryDirectory() as directory:
        missing = Path(directory) / "missing-bench.lz4"
        with subprocess.Popen(
            [engine],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            bufsize=0,
        ) as proc:
            def send(command):
                proc.stdin.write((command + "\n").encode())

            def receive(prefix):
                for line in iter(proc.stdout.readline, b""):
                    if line.startswith(prefix):
                        return line
                raise AssertionError(f"EOF waiting for {prefix!r}")

            try:
                send("uci")
                receive(b"uciok")
                send("setoption name Hash value 16")
                send("setoption name Threads value 16")
                send("setoption name NNUEHugePages value auto")
                send("setoption name NNUEFile value " + weight)
                send("isready")
                receive(b"readyok")

                send(f"bench 1 {missing}")
                send("isready")
                receive(b"readyok")

                send("position startpos moves 7,7 8,8 6,7")
                send("go depth 10")
                if receive(b"bestmove ").strip() == b"bestmove none":
                    raise AssertionError("no move after failed interactive bench")

                thp_kb = _read_linux_thp_kb(proc.pid)
                if thp_kb is not None and thp_kb > 80 * 1024:
                    raise AssertionError(
                        f"failed bench leaked single-thread evaluator THP into 16-thread engine: "
                        f"AnonHugePages={thp_kb / 1024:.1f} MiB"
                    )

                send("quit")
                if proc.wait() != 0:
                    raise AssertionError(f"engine exit {proc.returncode} after failed interactive bench")
            finally:
                if proc.poll() is None:
                    proc.kill()

    # Regression 3: interactive cross-rule `bench` (successful, missing weight, wrong-rule weight,
    # or omitted --nnue) must never drop or alter the parent UCI session's active NNUE weight,
    # and every bench command must actually execute and emit its expected diagnostic/output.
    # Use a space-free nonexistent relative filename so interactive UCI whitespace tokenization
    # never splits temp directories containing spaces.
    missing_uci = "momoku_nonexistent_crossrule_test_weight.lz4"
    stderr_chunks = []
    with subprocess.Popen(
        [engine],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        bufsize=0,
    ) as proc:
        import threading

        def _drain_stderr():
            for raw in iter(proc.stderr.readline, b""):
                stderr_chunks.append(raw.decode("utf-8", errors="replace"))

        err_thread = threading.Thread(target=_drain_stderr, daemon=True)
        err_thread.start()

        def send(command):
            proc.stdin.write((command + "\n").encode())

        def receive(prefix):
            for line in iter(proc.stdout.readline, b""):
                if line.startswith(prefix):
                    return line
            raise AssertionError(f"EOF waiting for {prefix!r}")

        try:
            send("uci")
            receive(b"uciok")
            send("setoption name Hash value 16")
            send("setoption name Threads value 1")
            send("setoption name NNUEFile value " + weight)
            send("isready")
            receive(b"readyok")

            send("position startpos moves 7,7 8,8 6,7")
            send("eval")
            baseline_eval = receive(b"info eval ").decode().strip()
            if not baseline_eval.endswith("nnue 1"):
                raise AssertionError(f"expected active NNUE baseline eval, got {baseline_eval!r}")
            send("policy")
            baseline_policy = receive(b"info policy ").decode().strip()
            if "nnue 1 " not in baseline_policy:
                raise AssertionError(f"expected active NNUE baseline policy, got {baseline_policy!r}")

            bench_cases = [
                ("missing-weight", f"bench --depth 1 --rule standard --nnue {missing_uci}", f"bench failed to load NNUE: Cannot open NNUE weights: {missing_uci}"),
                ("wrong-rule-weight", f"bench --depth 1 --rule standard --nnue {weight}", "bench failed to load NNUE: Mix9SVQ weights do not support rule 'standard'"),
                ("classical-internal", "bench --depth 1 --rule standard --nnue <internal>", "Rule                : standard"),
                ("no-nnue-mismatch", "bench --depth 1 --rule standard", "bench: loaded NNUE weight does not support rule 'standard'; pass --nnue (or --nnue-black/--nnue-white) or unload NNUE first"),
                ("renju-missing-pair", f"bench --depth 1 --rule renju --nnue-black {missing_uci} --nnue-white {missing_uci}", f"bench failed to load NNUE pair: Cannot open NNUE weights: {missing_uci}"),
                ("renju-wrong-rule-pair", f"bench --depth 1 --rule renju --nnue-black {weight} --nnue-white {weight}", "bench failed to load NNUE pair: Mix9SVQ weights do not support rule 'renju'"),
                ("renju-classical-internal", "bench --depth 1 --rule renju --nnue <internal>", "Rule                : renju"),
                ("renju-internal-pair", "bench --depth 1 --rule renju --nnue-black <internal> --nnue-white <internal>", "Rule                : renju"),
            ]
            # If the weight path itself has whitespace, interactive UCI whitespace tokenization
            # splits it, so only run interactive weight-path cases when the path has no spaces.
            if any(ch.isspace() for ch in weight):
                bench_cases = [c for c in bench_cases if weight not in c[1]]

            for label, bench_cmd, _expected_stderr in bench_cases:
                send(bench_cmd)
                send("isready")
                receive(b"readyok")
                send("eval")
                after_eval = receive(b"info eval ").decode().strip()
                if after_eval != baseline_eval:
                    raise AssertionError(
                        f"interactive cross-rule bench ({label}) altered parent session NNUE eval: "
                        f"{after_eval!r} != {baseline_eval!r}"
                    )
                send("policy")
                after_policy = receive(b"info policy ").decode().strip()
                if after_policy != baseline_policy:
                    raise AssertionError(
                        f"interactive cross-rule bench ({label}) altered parent session NNUE policy: "
                        f"{after_policy!r} != {baseline_policy!r}"
                    )

            # Regression 4: interactive `bench` during an active `go infinite` search must stop
            # the search first instead of deadlocking the protocol thread waiting for `stop`.
            send("position startpos moves 7,7 8,8 6,7")
            send("go infinite")
            send("bench --depth 1")
            send("stop")
            send("isready")
            receive(b"bestmove ")
            receive(b"readyok")
            send("quit")
            if proc.wait(timeout=10) != 0:
                raise AssertionError(f"engine exit {proc.returncode} after bench during go infinite")
            err_thread.join(timeout=5)
            full_err = "".join(stderr_chunks)
            err_lines = [ln.strip() for ln in full_err.splitlines()]
            expected_counts = {}
            for _label, _cmd, needle in bench_cases:
                expected_counts[needle] = expected_counts.get(needle, 0) + 1
            for needle, min_count in expected_counts.items():
                if "Mix9SVQ weights do not support rule " in needle:
                    got_count = sum(1 for ln in err_lines if ln.startswith(needle) and "(weight supports:" in ln)
                else:
                    got_count = sum(1 for ln in err_lines if ln == needle)
                if got_count < min_count:
                    raise AssertionError(
                        f"interactive cross-rule bench stderr expected >= {min_count} exact line(s) for {needle!r}, "
                        f"got {got_count}; stderr={full_err!r}"
                    )
        finally:
            if proc.poll() is None:
                proc.kill()

    # Optional real dual-weight Renju success, perspective parity (T-06), and active-state unload check (T-03b).
    w_dir = Path(weight).resolve().parent
    renju_b = w_dir / "mix9svqrenju_bs15_black.bin.lz4"
    renju_w = w_dir / "mix9svqrenju_bs15_white.bin.lz4"
    if renju_b.is_file() and renju_w.is_file():
        rb_res = subprocess.run(
            [engine, "bench", "--rule", "renju", "--depth", "1", "--nnue-black", str(renju_b), "--nnue-white", str(renju_w)],
            capture_output=True,
            text=True,
            timeout=30,
        )
        rb_out = rb_res.stdout + rb_res.stderr
        if rb_res.returncode != 0 or "Rule                : renju" not in rb_out or "NNUE enabled        : yes" not in rb_out:
            raise AssertionError(f"dual-weight Renju CLI bench failed: rc={rb_res.returncode}, out={rb_out!r}")

        def query_renju_eval_policy(opt_lines, pos_moves):
            script = (
                "uci\n"
                "setoption name Rule value renju\n"
                + "".join(f"{ln}\n" for ln in opt_lines)
                + "isready\n"
                + f"position startpos moves {pos_moves}\n"
                + "eval\npolicy\nquit\n"
            )
            r = subprocess.run([engine], input=script, capture_output=True, text=True, timeout=30)
            info_errs = [
                ln.strip() for ln in r.stdout.splitlines()
                if ln.startswith("info string ") and not ln.startswith("info string nnue_isa ")
            ]
            if r.returncode != 0 or r.stderr.strip() or info_errs:
                raise AssertionError(f"renju query failed: rc={r.returncode}, err={r.stderr!r}, info={info_errs!r}")
            evs = [ln.strip() for ln in r.stdout.splitlines() if ln.startswith("info eval ")]
            pls = [ln.strip() for ln in r.stdout.splitlines() if ln.startswith("info policy ")]
            if len(evs) != 1 or len(pls) != 1:
                raise AssertionError(f"unexpected eval/policy counts: evs={evs!r}, pls={pls!r}")
            if not evs[0].endswith("nnue 1") or "nnue 1 " not in pls[0]:
                raise AssertionError(f"expected active NNUE (nnue 1) in reference query, got {evs[0]!r} / {pls[0]!r}")
            return evs[0], pls[0]

        black_pos = "7,7 7,8"       # Black to move
        white_pos = "7,7 7,8 8,8"   # White to move
        ref_b_on_b = query_renju_eval_policy([f"setoption name NNUEFile value {renju_b}"], black_pos)
        ref_w_on_b = query_renju_eval_policy([f"setoption name NNUEFile value {renju_w}"], black_pos)
        ref_w_on_w = query_renju_eval_policy([f"setoption name NNUEFile value {renju_w}"], white_pos)
        ref_b_on_w = query_renju_eval_policy([f"setoption name NNUEFile value {renju_b}"], white_pos)
        if ref_b_on_b == ref_w_on_b:
            raise AssertionError(f"Renju B/W weights indistinguishable on Black perspective: {ref_b_on_b!r}")
        if ref_w_on_w == ref_b_on_w:
            raise AssertionError(f"Renju B/W weights indistinguishable on White perspective: {ref_w_on_w!r}")

        dual_script = (
            "uci\n"
            "setoption name Rule value renju\n"
            f"setoption name NNUEBlackFile value {renju_b}\n"
            f"setoption name NNUEWhiteFile value {renju_w}\n"
            "isready\n"
            f"position startpos moves {black_pos}\n"
            "eval\npolicy\n"
            f"position startpos moves {white_pos}\n"
            "eval\npolicy\n"
            # T-03b: from ACTIVE dual-weight Renju state, interactive dual-<internal> bench must disable NNUE
            # inside the bench and restore BOTH perspectives of the parent dual-weight session identically afterward.
            "bench --depth 1 --rule renju --nnue-black <internal> --nnue-white <internal>\n"
            "isready\n"
            f"position startpos moves {black_pos}\n"
            "eval\npolicy\n"
            f"position startpos moves {white_pos}\n"
            "eval\npolicy\n"
            # Active-state unload via dual-<internal> options (T-03b): must disable NNUE cleanly.
            "setoption name NNUEBlackFile value <internal>\n"
            "setoption name NNUEWhiteFile value <internal>\n"
            "isready\n"
            f"position startpos moves {black_pos}\n"
            "eval\npolicy\n"
            "quit\n"
        )
        ds = subprocess.run([engine], input=dual_script, capture_output=True, text=True, timeout=30)
        ds_info_errs = [
            ln.strip() for ln in ds.stdout.splitlines()
            if ln.startswith("info string ") and not ln.startswith("info string nnue_isa ")
        ]
        if ds.returncode != 0 or ds_info_errs:
            raise AssertionError(f"dual-weight Renju UCI session failed: rc={ds.returncode}, info={ds_info_errs!r}, err={ds.stderr!r}")
        ds_err_lines = [ln.strip() for ln in ds.stderr.splitlines() if ln.strip()]
        allowed_bench_prefixes = (
            "Position ",
            "===========================",
            "Rule                :",
            "NNUE enabled        :",
            "Total time (ms)     :",
            "Nodes searched      :",
            "Nodes/second        :",
            "Bench signature     :",
        )
        unexpected_err_lines = [ln for ln in ds_err_lines if not ln.startswith(allowed_bench_prefixes)]
        if unexpected_err_lines or "Rule                : renju" not in ds_err_lines or not any(
            ln.startswith("NNUE enabled        : no") for ln in ds_err_lines
        ):
            raise AssertionError(
                f"dual-<internal> bench from active Renju NNUE unexpected stderr: "
                f"unexpected={unexpected_err_lines!r}, err={ds.stderr!r}"
            )
        d_evals = [ln.strip() for ln in ds.stdout.splitlines() if ln.startswith("info eval ")]
        d_pols = [ln.strip() for ln in ds.stdout.splitlines() if ln.startswith("info policy ")]
        if len(d_evals) != 5 or len(d_pols) != 5:
            raise AssertionError(f"dual-weight Renju expected 5 eval+policy pairs, got {d_evals!r} / {d_pols!r}")
        if not (d_evals[0].endswith("nnue 1") and "nnue 1 " in d_pols[0] and d_evals[1].endswith("nnue 1") and "nnue 1 " in d_pols[1]):
            raise AssertionError(f"dual-weight Renju expected nnue 1 for both perspectives, got {d_evals[:2]!r} / {d_pols[:2]!r}")
        if (d_evals[0], d_pols[0]) != ref_b_on_b:
            raise AssertionError(f"dual-weight Renju Black perspective mismatch: {(d_evals[0], d_pols[0])!r} != {ref_b_on_b!r}")
        if (d_evals[1], d_pols[1]) != ref_w_on_w:
            raise AssertionError(f"dual-weight Renju White perspective mismatch: {(d_evals[1], d_pols[1])!r} != {ref_w_on_w!r}")
        if (d_evals[2], d_pols[2]) != ref_b_on_b:
            raise AssertionError(f"dual-<internal> bench altered restored parent Black perspective: {(d_evals[2], d_pols[2])!r} != {ref_b_on_b!r}")
        if (d_evals[3], d_pols[3]) != ref_w_on_w:
            raise AssertionError(f"dual-<internal> bench altered restored parent White perspective: {(d_evals[3], d_pols[3])!r} != {ref_w_on_w!r}")
        if not d_evals[4].endswith("nnue 0") or "nnue 0 " not in d_pols[4]:
            raise AssertionError(f"dual-<internal> unload from active Renju NNUE did not disable NNUE: {d_evals[4]!r} / {d_pols[4]!r}")


def check_renju_bench_cli(engine):
    with tempfile.TemporaryDirectory() as directory:
        missing_b = str(Path(directory) / "missing-black.lz4")
        missing_w = str(Path(directory) / "missing-white.lz4")

        # Classical Renju bench and dual-<internal> pair bench must both succeed.
        for label, args in (
            ("classical", ["bench", "--rule", "renju", "--depth", "1"]),
            ("internal-pair", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", "<internal>", "--nnue-white", "<internal>"]),
        ):
            ok = subprocess.run([engine, *args], capture_output=True, text=True, timeout=30)
            combined = ok.stdout + ok.stderr
            if ok.returncode != 0 or "Rule                : renju" not in combined or "NNUE enabled        : no" not in combined:
                raise AssertionError(f"renju bench ({label}) failed: rc={ok.returncode}, out={ok.stdout!r}, err={ok.stderr!r}")

        # P2-02 / T-03b: verify exact diagnostic lines for every rejected dual-weight flag combination
        # so unknown-flag positional fallthrough or error-branch substitution can never false-pass.
        bad_cases = [
            ("empty-black", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", ""], "bench: missing value for --nnue-black"),
            ("empty-white", ["bench", "--rule", "renju", "--depth", "1", "--nnue-white", ""], "bench: missing value for --nnue-white"),
            ("both-empty", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", "", "--nnue-white", ""], "bench: missing value for --nnue-black"),
            ("only-black", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", missing_b], "bench: both --nnue-black and --nnue-white must be specified together"),
            ("only-white", ["bench", "--rule", "renju", "--depth", "1", "--nnue-white", missing_w], "bench: both --nnue-black and --nnue-white must be specified together"),
            ("missing-pair", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", missing_b, "--nnue-white", missing_w], f"bench failed to load NNUE pair: Cannot open NNUE weights: {missing_b}"),
            ("mix-internal-black", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", "<internal>", "--nnue-white", missing_w], "bench failed to load NNUE pair: Both black and white NNUE weight paths must be specified"),
            ("mix-internal-white", ["bench", "--rule", "renju", "--depth", "1", "--nnue-black", missing_b, "--nnue-white", "<internal>"], "bench failed to load NNUE pair: Both black and white NNUE weight paths must be specified"),
            ("conflict-nnue-and-pair", ["bench", "--rule", "renju", "--depth", "1", "--nnue", missing_b, "--nnue-black", missing_b, "--nnue-white", missing_w], "bench: --nnue cannot be combined with --nnue-black / --nnue-white"),
        ]
        for label, args, expected_line in bad_cases:
            res = subprocess.run([engine, *args], capture_output=True, text=True, timeout=30)
            stderr_lines = [ln.strip() for ln in res.stderr.splitlines()]
            if res.returncode == 0 or expected_line not in stderr_lines:
                raise AssertionError(
                    f"renju bench ({label}) expected rc!=0 and exact stderr line {expected_line!r}, "
                    f"got rc={res.returncode}, out={res.stdout!r}, err={res.stderr!r}"
                )

        # Interactive UCI dual-weight bench parsing & error-path restoration (runs even without external weights).
        # Use space-free nonexistent relative filenames so %TEMP% directories with spaces cannot split tokens.
        uci_missing_b = "momoku_nonexistent_black_test.lz4"
        uci_missing_w = "momoku_nonexistent_white_test.lz4"
        uci_script = (
            "uci\n"
            "setoption name Rule value renju\n"
            "isready\n"
            "position startpos moves 7,7 8,8 6,7\n"
            "eval\n"
            "policy\n"
            f"bench --depth 1 --rule renju --nnue-black {uci_missing_b}\n"
            f"bench --depth 1 --rule renju --nnue-black <internal> --nnue-white {uci_missing_w}\n"
            f"bench --depth 1 --rule renju --nnue-black {uci_missing_b} --nnue-white {uci_missing_w}\n"
            "bench --depth 1 --rule renju --nnue-black <internal> --nnue-white <internal>\n"
            "isready\n"
            "eval\n"
            "policy\n"
            "quit\n"
        )
        uci_res = subprocess.run([engine], input=uci_script, capture_output=True, text=True, timeout=30)
        if uci_res.returncode != 0:
            raise AssertionError(f"interactive renju dual-weight bench session failed: rc={uci_res.returncode}, err={uci_res.stderr!r}")
        uci_err_lines = [ln.strip() for ln in uci_res.stderr.splitlines()]
        for expected_diag in (
            "bench: both --nnue-black and --nnue-white must be specified together",
            "bench failed to load NNUE pair: Both black and white NNUE weight paths must be specified",
            f"bench failed to load NNUE pair: Cannot open NNUE weights: {uci_missing_b}",
            "Rule                : renju",
        ):
            if expected_diag not in uci_err_lines:
                raise AssertionError(f"interactive renju bench stderr missing exact line {expected_diag!r}: {uci_res.stderr!r}")
        evals = [ln.strip() for ln in uci_res.stdout.splitlines() if ln.startswith("info eval ")]
        policies = [ln.strip() for ln in uci_res.stdout.splitlines() if ln.startswith("info policy ")]
        if len(evals) != 2 or evals[0] != evals[1] or len(policies) != 2 or policies[0] != policies[1]:
            raise AssertionError(f"interactive renju bench altered classical session eval/policy: evals={evals!r}, policies={policies!r}")

        # Verify `uci` reflects the active Rule's default consistently after Rule switching,
        # and interactive cross-rule `bench` inherits explicit setoption overrides without clobbering defaults.
        uci_rule_script = (
            "setoption name Rule value standard\n"
            "uci\n"
            "setoption name Rule value renju\n"
            "uci\n"
            "quit\n"
        )
        uci_rule_res = subprocess.run([engine], input=uci_rule_script, capture_output=True, text=True, timeout=30)
        if uci_rule_res.returncode != 0:
            raise AssertionError(f"rule-switch uci query failed: rc={uci_rule_res.returncode}, err={uci_rule_res.stderr!r}")
        rule_opt_lines = [
            ln.strip() for ln in uci_rule_res.stdout.splitlines() if ln.startswith("option name Rule type combo ")
        ]
        expected_rule_opts = [
            "option name Rule type combo default standard var freestyle var standard var renju",
            "option name Rule type combo default renju var freestyle var standard var renju",
        ]
        if rule_opt_lines != expected_rule_opts:
            raise AssertionError(f"uci Rule option default mismatch after switching rules: {rule_opt_lines!r}")

        def extract_bench_sig(res, label):
            if res.returncode != 0:
                raise AssertionError(f"{label} exited with code {res.returncode}: stderr={res.stderr!r}")
            bad_info = [
                ln.strip()
                for ln in res.stdout.splitlines()
                if ln.startswith("info string ") and not ln.startswith("info string nnue_isa ")
            ]
            if bad_info:
                raise AssertionError(f"{label} emitted unexpected UCI diagnostics: {bad_info!r}")
            err_lines = [ln.strip() for ln in res.stderr.splitlines() if ln.strip()]
            if any(ln.startswith("bench:") or ln.startswith("bench failed") for ln in err_lines):
                raise AssertionError(f"{label} reported bench error: {res.stderr!r}")
            if "Rule                : standard" not in err_lines:
                raise AssertionError(f"{label} did not report Rule=standard: {res.stderr!r}")
            nodes_vals = [ln.split(":", 1)[1].strip() for ln in err_lines if ln.startswith("Nodes searched")]
            sig_vals = [ln.split(":", 1)[1].strip() for ln in err_lines if ln.startswith("Bench signature")]
            if len(nodes_vals) != 1 or not nodes_vals[0].isdigit() or int(nodes_vals[0]) <= 0:
                raise AssertionError(f"{label} missing valid Nodes searched: {res.stderr!r}")
            if len(sig_vals) != 1 or not sig_vals[0].startswith("0x") or len(sig_vals[0]) <= 2:
                raise AssertionError(f"{label} missing valid Bench signature: {res.stderr!r}")
            int(sig_vals[0], 16)
            return int(nodes_vals[0]), sig_vals[0]

        cli_std = subprocess.run([engine, "bench", "--rule", "standard", "--depth", "6"], capture_output=True, text=True, timeout=30)
        uci_std_clean = subprocess.run(
            [engine],
            input="bench --rule standard --depth 6\nquit\n",
            capture_output=True,
            text=True,
            timeout=30,
        )
        # Disabling razoring and reverse futility pruning alters depth-6 node counts & signatures,
        # ensuring this test rejects silently dropped overrides as well as mismatched inheritance.
        override_cmds = "setoption name RazorMaxDepth value 0\nsetoption name FutilityMaxDepth value 0\n"
        uci_std_ovr_from_fs = subprocess.run(
            [engine],
            input=f"{override_cmds}bench --rule standard --depth 6\nquit\n",
            capture_output=True,
            text=True,
            timeout=30,
        )
        uci_std_ovr_direct = subprocess.run(
            [engine],
            input=f"setoption name Rule value standard\n{override_cmds}bench --rule standard --depth 6\nquit\n",
            capture_output=True,
            text=True,
            timeout=30,
        )
        sig_cli = extract_bench_sig(cli_std, "cli-standard-bench")
        sig_clean = extract_bench_sig(uci_std_clean, "uci-standard-clean-bench")
        sig_ovr_fs = extract_bench_sig(uci_std_ovr_from_fs, "uci-cross-rule-override-bench")
        sig_ovr_std = extract_bench_sig(uci_std_ovr_direct, "uci-direct-override-bench")
        if sig_clean != sig_cli:
            raise AssertionError(f"interactive cross-rule bench without overrides diverged from CLI bench: {sig_clean!r} != {sig_cli!r}")
        if sig_ovr_fs == sig_cli:
            raise AssertionError(f"explicit overrides did not take effect in interactive cross-rule bench: {sig_ovr_fs!r} == {sig_cli!r}")
        if sig_ovr_fs != sig_ovr_std:
            raise AssertionError(f"interactive cross-rule bench did not preserve explicit overrides: {sig_ovr_fs!r} != {sig_ovr_std!r}")


def check_database_protocol(engine_path: str) -> None:
    with tempfile.TemporaryDirectory() as directory:
        db_path = Path(directory) / "uci_test.db"
        proc = subprocess.Popen(
            [engine_path],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        assert proc.stdin is not None and proc.stdout is not None
        try:
            def send(cmd: str) -> None:
                proc.stdin.write((cmd + "\n").encode("utf-8"))
                proc.stdin.flush()

            def receive(prefix: bytes) -> bytes:
                while True:
                    line = proc.stdout.readline()
                    if not line:
                        raise AssertionError(f"EOF waiting for {prefix!r}")
                    if line.startswith(prefix):
                        return line

            send("uci")
            seen_db_opt = False
            seen_book_opt = False
            while True:
                line = proc.stdout.readline()
                if not line:
                    raise AssertionError("EOF waiting for uciok")
                if b"option name DatabaseFile" in line:
                    seen_db_opt = True
                if b"option name DatabaseBookMinDepth" in line:
                    seen_book_opt = True
                if line.strip() == b"uciok":
                    break
            if not seen_db_opt or not seen_book_opt:
                raise AssertionError("DatabaseFile or DatabaseBookMinDepth option missing from uci output")

            send("setoption name DatabaseBookMinDepth value 16")
            send("setoption name DatabaseBookMinDepth value 0")
            send(f"setoption name DatabaseFile value {db_path}")
            send("position startpos moves 7,7 8,8 2,2")
            send("dbput label ! value 77 depth 6 bound exact text forced test")
            receive(b"info string db put ok")
            send("dbquery")
            hit = receive(b"info string db hit")
            if b"label !" not in hit or b"value 77" not in hit or b"text forced test" not in hit:
                raise AssertionError(f"unexpected dbquery reply: {hit!r}")

            # Verify multi-rule isolation over UCI: switching to Standard must miss Freestyle entry.
            send("setoption name Rule value standard")
            send("dbquery")
            receive(b"info string db miss")
            send("dbput label none value -45 depth 8 bound exact text std entry")
            receive(b"info string db put ok")
            send("dbquery")
            std_hit = receive(b"info string db hit")
            if b"value -45" not in std_hit or b"text std entry" not in std_hit:
                raise AssertionError(f"unexpected Standard dbquery reply: {std_hit!r}")
            send("setoption name Rule value freestyle")
            send("dbquery")
            fs_hit = receive(b"info string db hit")
            if b"value 77" not in fs_hit:
                raise AssertionError(f"Freestyle DB entry disturbed by Standard write: {fs_hit!r}")

            send("dbsave")
            receive(b"info string db saved")
            if not db_path.is_file():
                raise AssertionError("dbsave did not create database file")

            # Verify child query & root forced move playout from parent position.
            send("position startpos moves 7,7 8,8")
            send("dbchildren")
            child = receive(b"info string dbchild ")
            if b"2,2" not in child or b"label !" not in child:
                raise AssertionError(f"unexpected dbchildren reply: {child!r}")
            receive(b"info string dbchildren count 1")

            send("go depth 4")
            bm = receive(b"bestmove ").strip()
            if bm != b"bestmove 2,2":
                raise AssertionError(f"expected forced DB bestmove 2,2, got {bm!r}")

            send("position startpos moves 7,7 8,8 2,2")
            send("dbdel")
            receive(b"info string db del removed")
            send("dbquery")
            receive(b"info string db miss")

            # [P2-03 / T08] DB write commands during `go infinite` must stop search instead of deadlocking `stop`,
            # and loading a corrupted DB must report an error while keeping the existing DB intact.
            send("position startpos moves 7,7 8,8 6,7")
            send("go infinite")
            send("dbsave")
            send("stop")
            send("isready")
            seen_bm = False
            seen_saved = False
            while True:
                line = proc.stdout.readline()
                if not line:
                    raise AssertionError("EOF waiting for readyok after dbsave during go infinite")
                if line.startswith(b"bestmove "):
                    seen_bm = True
                elif line.startswith(b"info string db saved "):
                    seen_saved = True
                elif line.startswith(b"readyok"):
                    break
            if not seen_bm or not seen_saved:
                raise AssertionError(f"expected bestmove and db saved during go infinite, got bm={seen_bm}, saved={seen_saved}")

            corrupt_path = Path(directory) / "corrupt.db"
            corrupt_path.write_bytes(b"\x04\x22\x4d\x18\x7f\x7f")
            send(f"setoption name DatabaseFile value {corrupt_path}")
            send("dbinfo")
            seen_err = False
            kept_old = False
            while True:
                line = proc.stdout.readline()
                if not line:
                    raise AssertionError("EOF waiting for dbinfo after corrupt DB load")
                if line.startswith(b"info string ") and b"LZ4" in line:
                    seen_err = True
                if line.startswith(b"info string db loaded "):
                    kept_old = str(db_path).encode("utf-8", errors="ignore") in line
                    break
            if not seen_err or not kept_old:
                raise AssertionError(f"corrupt DB load must fail and keep previous DB: err={seen_err}, kept={kept_old}")

            # [P2-04 / T08] A DB comment containing newline/CR/NUL must be escaped into one safe UCI line.
            import struct
            ctrl_db = Path(directory) / "ctrl_comment.db"
            meta_txt = b'charset="UTF-8"'
            comment_bytes = b"line1\nbestmove 0,0\r\tend\x00tail"
            raw_payload = bytearray()
            raw_payload += struct.pack("<I", 2)
            raw_payload += struct.pack("<H", 3) + bytes([0, 0, 0])
            raw_payload += struct.pack("<H", 5 + len(meta_txt)) + bytes([0, 0, 0, 0, 0]) + meta_txt
            raw_payload += struct.pack("<H", 5) + bytes([0, 15, 15, 7, 7])
            raw_payload += struct.pack("<Hbhh", 5 + len(comment_bytes), -1, 12, (4 << 2) | 3) + comment_bytes
            ctrl_db.write_bytes(bytes(raw_payload))
            send("setoption name DatabaseReadonly value true")
            send(f"setoption name DatabaseFile value {ctrl_db}")
            send("position startpos moves 7,7")
            send("isready")
            receive(b"readyok")
            send("dbquery")
            send("isready")
            query_lines = []
            while True:
                line = proc.stdout.readline()
                if not line:
                    raise AssertionError("EOF waiting for readyok after sanitized dbquery")
                if line.strip() == b"readyok":
                    break
                query_lines.append(line)
            if len(query_lines) != 1 or not query_lines[0].startswith(b"info string db hit "):
                raise AssertionError(f"expected exactly one db hit line before readyok, got: {query_lines!r}")
            if b"\\nbestmove 0,0\\r\\tend\\0tail" not in query_lines[0]:
                raise AssertionError(f"control characters in DB comment were not escaped cleanly: {query_lines[0]!r}")

            # [R2-P2-05] Switching DatabaseReadonly false -> true over UCI flushes dirty writes cleanly.
            rw_db = Path(directory) / "uci_rw_flush.db"
            send("setoption name DatabaseReadonly value false")
            send(f"setoption name DatabaseFile value {rw_db}")
            send("position startpos moves 7,7")
            send("dbput label none value 88 depth 6 bound exact")
            receive(b"info string db put ok")
            send("setoption name DatabaseReadonly value true")
            send("dbinfo")
            rw_info = receive(b"info string db loaded ")
            if b"dirty 0 readonly 1" not in rw_info or not rw_db.is_file():
                raise AssertionError(f"DatabaseReadonly false->true must flush DB cleanly, got {rw_info!r}")

            # [T09] Bundled data/freestyle15.db must exist and pass Swap1 & P1-06 losing-move ordering checks.
            bundled_db = Path(__file__).resolve().parents[1] / "data" / "freestyle15.db"
            if not bundled_db.is_file():
                raise AssertionError(f"bundled opening database missing: {bundled_db}")
            send("setoption name DatabaseReadonly value true")
            send(f"setoption name DatabaseFile value {bundled_db}")
            send("dbinfo")
            info_line = receive(b"info string db loaded ")
            if b"records " not in info_line:
                raise AssertionError(f"unexpected bundled dbinfo: {info_line!r}")
            send("position startpos")
            send("dbquery")
            empty_hit = receive(b"info string db hit ")
            if b"label none value 352 depth 30 bound exact" not in empty_hit:
                raise AssertionError(f"bundled DB empty board must match lifted center eval (depth 30): {empty_hit!r}")
            send("position startpos moves 7,7")
            send("dbquery")
            center_hit = receive(b"info string db hit ")
            if b"label none value -352 depth 29 bound exact" not in center_hit:
                raise AssertionError(f"bundled DB center (7,7) mismatch: {center_hit!r}")
            send("position startpos moves 2,11")
            send("dbquery")
            receive(b"info string db hit ")
            send("position startpos moves 7,7 7,6 8,6")
            send("dbquery")
            receive(b"info string db hit ")
            # Verify ply-1 `go swapable` uses bundled DB directly: center (7,7) -> instant swap; corner (0,0) -> refute.
            send("position startpos moves 7,7")
            send("go depth 4 swapable")
            swap_reply = receive(b"bestmove ").strip()
            if swap_reply != b"bestmove swap":
                raise AssertionError(f"bundled DB must instantly swap on (7,7), got {swap_reply!r}")
            send("position startpos moves 0,0")
            send("go depth 4 swapable")
            keep_reply = receive(b"bestmove ").strip()
            if keep_reply in (b"bestmove none", b"bestmove swap"):
                raise AssertionError(f"bundled DB must keep and refute corner (0,0), got {keep_reply!r}")
            # [P1-06] Known LABEL_LOSE child (4,5) on `1,4 9,8 3,6` must not be chosen at nodes=1.
            send("position startpos moves 1,4 9,8 3,6")
            send("go nodes 1")
            lose_guard_reply = receive(b"bestmove ").strip()
            if lose_guard_reply == b"bestmove 4,5":
                raise AssertionError("bundled DB must not promote known LABEL_LOSE move 4,5 ahead of unknown moves")

            # [R6-P2-02] Non-ASCII UTF-8 DatabaseFile path (e.g. Windows ACP 936 temp dir) must load the
            # real non-empty database rather than mojibake-creating an empty DB, and echo exact UTF-8 path.
            utf8_dir = Path(directory) / "测试_中文_db"
            utf8_dir.mkdir(parents=True, exist_ok=True)
            utf8_db = utf8_dir / "freestyle15.db"
            shutil.copyfile(bundled_db, utf8_db)
            send("setoption name DatabaseReadonly value true")
            send(f"setoption name DatabaseFile value {utf8_db}")
            send("dbinfo")
            utf8_info = receive(b"info string db loaded ")
            expected_utf8_path = str(utf8_db).encode("utf-8")
            if expected_utf8_path not in utf8_info or b"records 6160 " not in utf8_info:
                raise AssertionError(
                    f"UTF-8 non-ASCII DatabaseFile path failed to load 6160 records or echoed wrong path: {utf8_info!r}"
                )
            send("position startpos")
            send("dbquery")
            utf8_hit = receive(b"info string db hit ")
            if b"label none value 352 depth 30 bound exact" not in utf8_hit:
                raise AssertionError(f"UTF-8 non-ASCII DB query mismatch: {utf8_hit!r}")

            send("quit")
            if proc.wait(timeout=10) != 0:
                raise AssertionError(f"engine exit {proc.returncode} in check_database_protocol")
        finally:
            if proc.poll() is None:
                proc.kill()

        # [P1-01 + P2-03] Concurrent independent CLI writers must never silently overwrite each
        # other's saved records, and exit-time flush failure on BOTH `quit` and EOF must emit
        # `info string db error` + stderr diagnostic and return non-zero exit code.
        for exit_mode in ("quit", "eof"):
            shared_db = Path(directory) / f"concurrent_exit_{exit_mode}.db"
            # Seed initial DB S.
            seed_proc = subprocess.run(
                [engine_path],
                input=(
                    f"setoption name DatabaseFile value {shared_db}\n"
                    "setoption name DatabaseReadonly value false\n"
                    "position startpos moves 7,7\n"
                    "dbput label none value 12 depth 6 bound exact text seed\n"
                    "dbsave\n"
                    "quit\n"
                ).encode("utf-8"),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=15,
                check=False,
            )
            if seed_proc.returncode != 0 or b"info string db saved " not in seed_proc.stdout:
                raise AssertionError(
                    f"seed process failed ({exit_mode}): stdout={seed_proc.stdout!r} stderr={seed_proc.stderr!r}"
                )

            # Launch stale writer B first so it snapshots S.
            with subprocess.Popen(
                [engine_path],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                bufsize=0,
            ) as proc_b:
                try:
                    proc_b.stdin.write(
                        (
                            f"setoption name DatabaseFile value {shared_db}\n"
                            "setoption name DatabaseReadonly value false\n"
                            "position startpos moves 7,7 8,8\n"
                            "dbput label none value -20 depth 6 bound exact text from-B\n"
                            "isready\n"
                        ).encode("utf-8")
                    )
                    proc_b.stdin.flush()
                    put_ok_b = False
                    for line in iter(proc_b.stdout.readline, b""):
                        if line.startswith(b"info string db put ok"):
                            put_ok_b = True
                        if line.startswith(b"readyok"):
                            break
                    else:
                        raise AssertionError(f"proc_b EOF before readyok ({exit_mode})")
                    if not put_ok_b:
                        raise AssertionError(f"proc_b dbput did not succeed ({exit_mode})")

                    # Writer A opens S, writes X, and saves S + X to disk.
                    proc_a = subprocess.run(
                        [engine_path],
                        input=(
                            f"setoption name DatabaseFile value {shared_db}\n"
                            "setoption name DatabaseReadonly value false\n"
                            "position startpos moves 7,7 7,8\n"
                            "dbput label ! value 35 depth 8 bound exact text from-A\n"
                            "dbsave\n"
                            "quit\n"
                        ).encode("utf-8"),
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        timeout=15,
                        check=False,
                    )
                    if proc_a.returncode != 0 or b"info string db saved " not in proc_a.stdout:
                        raise AssertionError(f"writer A failed ({exit_mode}): {proc_a.stdout!r} {proc_a.stderr!r}")

                    # Now ask stale writer B to exit via `quit` or EOF.
                    if exit_mode == "quit":
                        proc_b.stdin.write(b"quit\n")
                        proc_b.stdin.flush()
                    proc_b.stdin.close()
                    out_b = proc_b.stdout.read()
                    err_b = proc_b.stderr.read()
                    rc_b = proc_b.wait(timeout=15)
                    if rc_b == 0:
                        raise AssertionError(
                            f"P2-03 ({exit_mode}): expected non-zero exit code on failed exit flush, got 0"
                        )
                    if b"info string db error " not in out_b or b"database flush on exit failed:" not in err_b:
                        raise AssertionError(
                            f"P2-03 ({exit_mode}): missing exit flush diagnostics: stdout={out_b!r} stderr={err_b!r}"
                        )
                finally:
                    if proc_b.poll() is None:
                        proc_b.kill()

            # Verify writer A's record X survived on disk and writer B's record Y did NOT overwrite it.
            verify_proc = subprocess.run(
                [engine_path],
                input=(
                    f"setoption name DatabaseFile value {shared_db}\n"
                    "position startpos moves 7,7 7,8\n"
                    "dbquery\n"
                    "position startpos moves 7,7 8,8\n"
                    "dbquery\n"
                    "quit\n"
                ).encode("utf-8"),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=15,
                check=False,
            )
            if (
                verify_proc.returncode != 0
                or b"info string db hit label ! value 35 depth 8 bound exact text from-A" not in verify_proc.stdout
                or b"info string db miss" not in verify_proc.stdout
            ):
                raise AssertionError(
                    f"P1-01 ({exit_mode}): disk DB state corrupted after refused exit flush: {verify_proc.stdout!r}"
                )


def check_piskvork_protocol(engine, weight=None):
    import os
    import time

    def clean_env(overrides=None):
        full_env = os.environ.copy()
        for k in ("MOMOKU_NNUE_WEIGHT", "MOMOKU_NNUE_BLACK_WEIGHT", "MOMOKU_NNUE_WHITE_WEIGHT", "MOMOKU_NNUE_DIR"):
            full_env.pop(k, None)
        if overrides:
            full_env.update(overrides)
        return full_env

    class PiskvorkClient:
        def __init__(self, args=(), *, env=None):
            self.proc = subprocess.Popen(
                [engine, *args],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                bufsize=1,
                env=clean_env(env),
            )
            self.messages = []

        def __enter__(self):
            return self

        def __exit__(self, exc_type, exc, tb):
            try:
                if self.proc.poll() is None:
                    try:
                        self.send("END")
                    except OSError:
                        pass
                    self.proc.wait(timeout=10)
            finally:
                if self.proc.poll() is None:
                    self.proc.kill()

        def send(self, *commands):
            for cmd in commands:
                self.proc.stdin.write(cmd + "\n")
            self.proc.stdin.flush()

        def recv_reply(self):
            msgs = []
            for raw in iter(self.proc.stdout.readline, ""):
                ln = raw.strip()
                if not ln:
                    continue
                if ln.startswith("MESSAGE "):
                    msgs.append(ln)
                    self.messages.append(ln)
                    continue
                return ln, msgs
            raise AssertionError("EOF waiting for Piskvork reply")

        def recv_message_matching(self, predicate):
            for raw in iter(self.proc.stdout.readline, ""):
                ln = raw.strip()
                if not ln:
                    continue
                if ln.startswith("MESSAGE "):
                    self.messages.append(ln)
                if predicate(ln):
                    return ln
            raise AssertionError("EOF waiting for matching Piskvork message")

        def finish(self):
            self.send("END")
            rc = self.proc.wait(timeout=10)
            err = self.proc.stderr.read()
            if rc != 0:
                raise AssertionError(f"piskvork exited with rc={rc}, stderr={err!r}")

    # 1. Auto-detection on first Piskvork command (no --piskvork flag), core Gomocup commands,
    #    START 15 15 (P1-01), grouped/alternating BOARD, Standard & Renju rules, YXSHOWFORBID,
    #    MAX_MEMORY / HASH_SIZE cap (P1-03), TAKEBACK, RESTART, MAX_NODE -1 (P2-02).
    std_b_moves = [(5, 7), (6, 7), (7, 7), (9, 7), (10, 7), (7, 6), (7, 8), (7, 9)]
    std_w_moves = [(7, 5), (0, 1), (0, 3), (14, 0), (14, 2), (14, 4), (0, 6), (0, 8)]
    grouped_board_cmds = ["BOARD"] + [f"{x},{y},1" for x, y in std_b_moves] + [f"{x},{y},2" for x, y in std_w_moves] + ["DONE"]
    rj_w_black = [(0, 0), (0, 2), (0, 4), (0, 6), (0, 8), (14, 0)]
    rj_w_white = [(5, 7), (6, 7), (7, 7), (9, 7), (10, 7)]
    rj_white_board = ["BOARD"]
    for i in range(len(rj_w_black)):
        rj_white_board.append(f"{rj_w_black[i][0]},{rj_w_black[i][1]},2")
        if i < len(rj_w_white):
            rj_white_board.append(f"{rj_w_white[i][0]},{rj_w_white[i][1]},1")
    rj_white_board.append("DONE")

    with PiskvorkClient() as cli:
        cli.send("ABOUT")
        about, _ = cli.recv_reply()
        if not about.startswith('name="MeterEngine", version='):
            raise AssertionError(f"unexpected ABOUT reply: {about!r}")

        for bad_start in ("START 19", "START 15 19", "RECTSTART 15,14"):
            cli.send(bad_start)
            r, _ = cli.recv_reply()
            if not r.startswith("ERROR "):
                raise AssertionError(f"{bad_start!r} must fail with ERROR, got {r!r}")

        for good_start in ("START 15 15", "RECTSTART 15,15"):
            cli.send(good_start)
            r, _ = cli.recv_reply()
            if r != "OK":
                raise AssertionError(f"{good_start!r} must reply OK, got {r!r}")

        # P1-03 (c-gomoku-cli startup order): without --hash or prior INFO MAX_MEMORY,
        # START 15 must NOT spike TT to 312 MiB before INFO MAX_MEMORY arrives.
        cli.send("YXSHOWHASHUSAGE")
        pre_mem_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        if "16 MB" not in pre_mem_msg:
            raise AssertionError(f"default START must keep 16 MB TT until MAX_MEMORY or search, got {pre_mem_msg!r}")

        # P1-03: MAX_MEMORY 64 MiB reserves NNUE+process headroom and caps later HASH_SIZE requests.
        cli.send("INFO MAX_MEMORY 67108864", "INFO HASH_SIZE 131072", "YXSHOWHASHUSAGE")
        hash_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        hash_mb = int(hash_msg.split("Transposition table size:")[1].strip().split()[0])
        if hash_mb > 26:
            raise AssertionError(f"MAX_MEMORY 64 MiB must reserve NNUE headroom and cap HASH_SIZE, got {hash_msg!r}")

        # P1-03: 350 MiB budget reserves more headroom under Renju dual-network than Freestyle,
        # and scales per-thread headroom for dual-perspective NNUE Evaluators at high thread counts.
        cli.send("INFO MAX_MEMORY 367001600", "INFO HASH_SIZE 524288", "YXSHOWHASHUSAGE")
        fs_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        fs_mb = int(fs_msg.split("Transposition table size:")[1].strip().split()[0])
        if fs_mb > 312:
            raise AssertionError(f"350 MiB Freestyle budget exceeded safe TT cap: {fs_msg!r}")

        cli.send("INFO THREAD_NUM 16", "YXSHOWHASHUSAGE")
        mt16_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        mt16_mb = int(mt16_msg.split("Transposition table size:")[1].strip().split()[0])
        if mt16_mb > 188 or mt16_mb >= fs_mb:
            raise AssertionError(
                f"350 MiB 16-thread NNUE budget must reserve >=8 MiB/thread Evaluator headroom: {mt16_msg!r} vs 1T {fs_msg!r}"
            )
        cli.send("INFO THREAD_NUM 1")

        cli.send(
            "INFO TIMEOUT_TURN 500",
            "INFO TIMEOUT_MATCH 60000",
            "INFO TIME_LEFT 60000",
            "INFO TIME_INCREMENT 500",
            "INFO THREAD_NUM 1",
            "INFO MAX_DEPTH 4",
            "INFO MAX_NODE 0",
            "INFO SHOW_DETAIL 2",
            "INFO GAME_TYPE 2",
            "BEGIN",
        )
        m0, _ = cli.recv_reply()
        if m0 != "7,7":
            raise AssertionError(f"expected BEGIN -> 7,7, got {m0!r}")

        cli.send("TURN 7,7")
        r, _ = cli.recv_reply()
        if not r.startswith("ERROR "):
            raise AssertionError(f"expected occupied-square ERROR on TURN 7,7, got {r!r}")

        cli.send("TURN 7,8")
        m1, msgs1 = cli.recv_reply()
        parts = m1.split(",")
        if len(parts) != 2 or not all(p.isdigit() and 0 <= int(p) < 15 for p in parts) or m1 in ("7,7", "7,8"):
            raise AssertionError(f"invalid TURN reply: {m1!r}")
        if not any(ln.startswith("MESSAGE depth ") and " pv " in ln for ln in msgs1):
            raise AssertionError(f"expected Rapfi-style MESSAGE depth/pv line: {msgs1!r}")

        cli.send("YXHASHCLEAR")
        cli.recv_message_matching(lambda ln: "Transposition table cleared." in ln)

        cli.send("RESTART")
        r, _ = cli.recv_reply()
        if r != "OK":
            raise AssertionError(f"expected RESTART -> OK, got {r!r}")

        cli.send("INFO RULE 1", *grouped_board_cmds)
        r, _ = cli.recv_reply()
        if r != "7,10":
            raise AssertionError(f"Standard grouped BOARD must pick exact-5 7,10 over overline 8,7, got {r!r}")

        cli.send("INFO RULE 4", "YXSHOWHASHUSAGE")
        rj_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        rj_mb = int(rj_msg.split("Transposition table size:")[1].strip().split()[0])
        if rj_mb >= fs_mb or rj_mb > 294:
            raise AssertionError(f"Renju dual-weight 350 MiB budget must reserve more headroom than Freestyle: {rj_msg!r} vs {fs_msg!r}")

        cli.send(*grouped_board_cmds)
        r, _ = cli.recv_reply()
        if r != "7,10":
            raise AssertionError(f"Renju Black grouped BOARD must pick exact-5 7,10 over forbidden 8,7, got {r!r}")

        cli.send(
            "YXBOARD",
            *[f"{x},{y},1" for x, y in std_b_moves],
            *[f"{x},{y},2" for x, y in std_w_moves],
            "DONE",
            "YXSHOWFORBID",
        )
        forbid_line, _ = cli.recv_reply()
        if not forbid_line.startswith("FORBID ") or "0807" not in forbid_line or not forbid_line.endswith("."):
            raise AssertionError(f"YXSHOWFORBID must report forbidden overline 0807, got {forbid_line!r}")

        cli.send("TURN 8,7")
        r, _ = cli.recv_reply()
        if not r.startswith("ERROR "):
            raise AssertionError(f"Renju TURN on forbidden square 8,7 must return ERROR, got {r!r}")

        cli.send(*rj_white_board)
        r, _ = cli.recv_reply()
        if r != "8,7":
            raise AssertionError(f"Renju White BOARD must win with 6-in-a-row 8,7, got {r!r}")

        cli.send("BOARD", "7,7,1", "7,8,1", "DONE")
        r, _ = cli.recv_reply()
        if not r.startswith("ERROR "):
            raise AssertionError(f"unbalanced BOARD must return ERROR, got {r!r}")

        cli.send("BOARD", "7,7,1", "7,7,2", "DONE")
        r, _ = cli.recv_reply()
        if not r.startswith("ERROR "):
            raise AssertionError(f"duplicate BOARD must return ERROR, got {r!r}")

        cli.finish()

    # 2. P1-02: Real-time interactive YXSTOP & END interruption during a long search.
    with PiskvorkClient(["--piskvork", "--hash", "16", "--threads", "1"]) as cli:
        cli.send("YXSHOWHASHUSAGE")
        init_hash = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
        if "16 MB" not in init_hash:
            raise AssertionError(f"--hash 16 must construct 16 MB TT directly, got {init_hash!r}")

        cli.send("START 15")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("START 15 failed")

        cli.send("INFO TIMEOUT_TURN 3000", "INFO TIMEOUT_MATCH 0", "INFO MAX_DEPTH 0", "INFO MAX_NODE 0", "TURN 7,7")
        cli.recv_message_matching(lambda ln: ln.startswith("MESSAGE depth "))
        t0 = time.monotonic()
        # R2-P2-04: non-mutating INFO SHOW_DETAIL during search must not block subsequent YXSTOP.
        cli.send("INFO SHOW_DETAIL 1", "YXSTOP")
        move_after_stop, _ = cli.recv_reply()
        stop_elapsed = time.monotonic() - t0
        if stop_elapsed > 1.2 or "," not in move_after_stop:
            raise AssertionError(f"YXSTOP after INFO SHOW_DETAIL failed to interrupt search promptly: move={move_after_stop!r} elapsed={stop_elapsed:.3f}s")
        cli.send("INFO SHOW_DETAIL 2")

        # Verify subsequent command responds cleanly immediately after YXSTOP.
        cli.send("ABOUT")
        about2, _ = cli.recv_reply()
        if not about2.startswith('name="MeterEngine"'):
            raise AssertionError(f"ABOUT after YXSTOP failed: {about2!r}")

        # P2-02: MAX_NODE -1 clears a previous node cap.
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed")
        cli.send("INFO MAX_NODE 100", "INFO TIMEOUT_TURN 1000", "TURN 7,7")
        _, capped_msgs = cli.recv_reply()
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed")
        cli.send("INFO MAX_NODE -1", "INFO MAX_DEPTH 5", "INFO TIMEOUT_TURN 2000", "TURN 7,7")
        _, uncapped_msgs = cli.recv_reply()
        if not any(ln.startswith("MESSAGE depth 5-") for ln in uncapped_msgs):
            raise AssertionError(f"INFO MAX_NODE -1 failed to clear earlier MAX_NODE 100 limit: {uncapped_msgs!r} (capped={capped_msgs!r})")

        # P2-01: RESTART resets consumed match clock even without re-sending TIMEOUT_MATCH.
        # Verify depth reaches >= 9 (which 1ms stale clock cannot reach on a 3-ply position).
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed")
        cli.send("INFO MAX_DEPTH 0", "INFO TIMEOUT_TURN 0", "INFO TIMEOUT_MATCH 15000", "INFO TIME_LEFT 2", "BOARD", "7,7,2", "8,8,1", "6,7,2", "DONE")
        _, low_msgs = cli.recv_reply()
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed")
        cli.send("INFO MAX_DEPTH 9", "BOARD", "7,7,2", "8,8,1", "6,7,2", "DONE")
        _, fresh_msgs = cli.recv_reply()
        if not any(ln.startswith("MESSAGE depth 9-") for ln in fresh_msgs):
            raise AssertionError(f"RESTART inherited stale consumed match clock: fresh={fresh_msgs!r} low={low_msgs!r}")

        # Multi-thread Piskvork: 4-thread MAX_NODE search (strict zero overshoot) and async YXSTOP (exercises TSan).
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed before MT Piskvork test")
        cli.send("INFO THREAD_NUM 4", "INFO MAX_DEPTH 0", "INFO MAX_NODE 4000", "INFO TIMEOUT_TURN 2000", "TURN 7,7")
        mt_node_mv, mt_node_msgs = cli.recv_reply()
        if "," not in mt_node_mv or mt_node_mv == "7,7":
            raise AssertionError(f"4-thread Piskvork MAX_NODE search returned invalid move: {mt_node_mv!r}")
        mt_reported_nodes = []
        for ln in mt_node_msgs:
            if ln.startswith("MESSAGE depth ") and " n " in ln:
                tok = ln.split(" n ", 1)[1].split()[0]
                if tok.endswith("M"):
                    mt_reported_nodes.append(int(float(tok[:-1]) * 1_000_000))
                elif tok.endswith("K"):
                    mt_reported_nodes.append(int(tok[:-1]) * 1_000)
                elif tok.isdigit():
                    mt_reported_nodes.append(int(tok))
        if not mt_reported_nodes or max(mt_reported_nodes) > 4000:
            raise AssertionError(
                f"4-thread Piskvork MAX_NODE 4000 must report nodes <= 4000: nodes={mt_reported_nodes!r} msgs={mt_node_msgs!r}"
            )

        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed before MT YXSTOP test")
        cli.send("INFO MAX_NODE -1", "INFO MAX_DEPTH 0", "INFO TIMEOUT_MATCH 0", "INFO TIMEOUT_TURN 3000", "TURN 7,7")
        cli.recv_message_matching(lambda ln: ln.startswith("MESSAGE depth "))
        t_mt_stop = time.monotonic()
        cli.send("YXSTOP")
        mt_stop_mv, _ = cli.recv_reply()
        mt_stop_elapsed = time.monotonic() - t_mt_stop
        if mt_stop_elapsed > 1.2 or "," not in mt_stop_mv:
            raise AssertionError(
                f"4-thread YXSTOP failed to interrupt search promptly: move={mt_stop_mv!r} elapsed={mt_stop_elapsed:.3f}s"
            )
        cli.send("INFO THREAD_NUM 1")

        # Verify END interrupts a long search immediately.
        cli.send("RESTART")
        if cli.recv_reply()[0] != "OK":
            raise AssertionError("RESTART failed")
        cli.send("INFO MAX_DEPTH 0", "INFO TIMEOUT_MATCH 0", "INFO TIMEOUT_TURN 3000", "TURN 7,7")
        cli.recv_message_matching(lambda ln: ln.startswith("MESSAGE depth "))
        t_end = time.monotonic()
        cli.finish()
        end_elapsed = time.monotonic() - t_end
        if end_elapsed > 1.2:
            raise AssertionError(f"END failed to interrupt active search promptly: elapsed={end_elapsed:.3f}s")

    # 3. TAKEBACK roundtrip + CLI flag validation (including P2-03 partial pair / conflict checks)
    with PiskvorkClient(["--piskvork", "--hash", "16", "--threads", "1"]) as cli:
        cli.send("START 15")
        assert cli.recv_reply()[0] == "OK"
        cli.send("INFO MAX_DEPTH 2", "BEGIN")
        assert cli.recv_reply()[0] == "7,7"
        cli.send("TAKEBACK 0,0")
        assert cli.recv_reply()[0] == "ERROR Takeback square does not match last move"
        cli.send("TAKEBACK 7,7")
        assert cli.recv_reply()[0] == "OK"
        cli.send("BEGIN")
        assert cli.recv_reply()[0] == "7,7"
        cli.finish()

    for bad_args, needle in (
        (["--bogus-flag"], "unknown option"),
        (["--piskvork", "--nnue-black", "b.lz4"], "must be specified together"),
        (["--piskvork", "--nnue", "a.lz4", "--nnue-black", "b.lz4", "--nnue-white", "w.lz4"], "cannot be combined"),
    ):
        bad_cli = subprocess.run([engine, *bad_args], capture_output=True, text=True, timeout=15)
        if bad_cli.returncode == 0 or needle not in bad_cli.stderr:
            raise AssertionError(f"expected non-zero exit with {needle!r} for {bad_args!r}, got rc={bad_cli.returncode}, err={bad_cli.stderr!r}")

    # 4. P2-03: Explicit missing NNUE fails closed with ERROR (never falls back to dir or classical);
    #    explicit <internal> disables auto-discovery and reports classical mode accurately;
    #    incomplete Renju INFO NNUE_BLACK_FILE fails closed on START.
    with tempfile.TemporaryDirectory() as tmpdir:
        missing_w = str(Path(tmpdir) / "does-not-exist.lz4")
        if weight:
            shutil.copyfile(weight, Path(tmpdir) / "mix9svqfreestyle_bsmix.bin.lz4")

        with PiskvorkClient(["--piskvork", "--nnue", missing_w], env={"MOMOKU_NNUE_DIR": tmpdir}) as cli:
            cli.send("START 15")
            r, _ = cli.recv_reply()
            if not r.startswith("ERROR Failed to load NNUE:"):
                raise AssertionError(f"explicit missing --nnue must fail START with ERROR, got {r!r}")
            cli.finish()

        with PiskvorkClient(["--piskvork", "--nnue", "<internal>"], env={"MOMOKU_NNUE_DIR": tmpdir}) as cli:
            cli.send("START 15")
            r, msgs = cli.recv_reply()
            if r != "OK" or any("Loaded Mix9SVQ NNUE" in m for m in msgs) or not any("Using classical evaluation (<internal>)" in m for m in msgs):
                raise AssertionError(f"--nnue <internal> must report classical mode without loading dir weights: r={r!r} msgs={msgs!r}")
            # Explicit classical mode skips NNUE Evaluator headroom so 16T gets more TT than NNUE mode.
            cli.send("INFO MAX_MEMORY 367001600", "INFO HASH_SIZE 524288", "INFO THREAD_NUM 16", "YXSHOWHASHUSAGE")
            cls16_msg = cli.recv_message_matching(lambda ln: "Transposition table size:" in ln)
            cls16_mb = int(cls16_msg.split("Transposition table size:")[1].strip().split()[0])
            if cls16_mb <= 188 or cls16_mb > 274:
                raise AssertionError(
                    f"350 MiB 16-thread classical budget should allocate (188, 274] MB TT, got {cls16_msg!r}"
                )
            cli.finish()

        with PiskvorkClient(["--piskvork", "--rule", "renju", "--nnue", missing_w]) as cli:
            cli.send("START 15")
            r, _ = cli.recv_reply()
            if not r.startswith("ERROR Failed to load Renju NNUE:"):
                raise AssertionError(f"Renju with missing --nnue must fail closed, got {r!r}")
            cli.finish()

        with PiskvorkClient(
            ["--piskvork", "--rule", "renju", "--nnue", "<internal>"],
            env={"MOMOKU_NNUE_BLACK_WEIGHT": missing_w, "MOMOKU_NNUE_WHITE_WEIGHT": missing_w},
        ) as cli:
            cli.send("START 15")
            r, msgs = cli.recv_reply()
            if r != "OK" or not any("Using classical evaluation (<internal>)" in m for m in msgs):
                raise AssertionError(f"Renju --nnue <internal> must override env weights cleanly: r={r!r} msgs={msgs!r}")
            cli.finish()

        # R2-P2-05: Failed NNUE config during TURN must not mutate board state before rejecting.
        with PiskvorkClient(["--piskvork", "--nnue", "<internal>"]) as cli:
            cli.send("START 15")
            assert cli.recv_reply()[0] == "OK"
            cli.send(f"INFO NNUE_FILE {missing_w}")
            assert cli.recv_reply()[0].startswith("ERROR Failed to load NNUE:")
            cli.send("TURN 7,7")
            assert cli.recv_reply()[0].startswith("ERROR Failed to load NNUE:")
            cli.send("INFO NNUE_FILE <internal>", "INFO MAX_DEPTH 2", "TURN 7,7")
            recovered_mv, _ = cli.recv_reply()
            if "," not in recovered_mv or recovered_mv == "7,7":
                raise AssertionError(f"TURN 7,7 after NNUE recovery should succeed cleanly, got {recovered_mv!r}")
            cli.finish()

        with PiskvorkClient() as cli:
            cli.send("INFO RULE 4", f"INFO NNUE_BLACK_FILE {missing_w}", "START 15")
            r, _ = cli.recv_reply()
            if not r.startswith("ERROR Incomplete Renju NNUE config:"):
                raise AssertionError(f"incomplete Renju INFO NNUE_BLACK_FILE must fail START with ERROR, got {r!r}")
            cli.finish()

    # 5. Real NNUE loading via explicit --nnue flag and MOMOKU_NNUE_DIR auto-discovery (Freestyle + optional Renju).
    if weight:
        with PiskvorkClient(["--piskvork", "--nnue", weight, "--hash", "32", "--threads", "1"]) as cli:
            cli.send("START 15")
            r, msgs = cli.recv_reply()
            if r != "OK" or not any("Loaded Mix9SVQ NNUE:" in m for m in msgs):
                raise AssertionError(f"expected Mix9SVQ load message with --nnue: r={r!r} msgs={msgs!r}")
            cli.send(
                "INFO TIMEOUT_MATCH 60000",
                "INFO TIME_LEFT 60000",
                "INFO TIME_INCREMENT 500",
                "INFO MAX_DEPTH 4",
                "BOARD",
                "7,7,2",
                "8,8,1",
                "6,7,2",
                "DONE",
            )
            mv, _ = cli.recv_reply()
            if "," not in mv:
                raise AssertionError(f"unexpected --nnue Piskvork move: {mv!r}")
            cli.finish()

        with tempfile.TemporaryDirectory() as tmpdir:
            shutil.copyfile(weight, Path(tmpdir) / "mix9svqfreestyle_bsmix.bin.lz4")
            with PiskvorkClient([], env={"MOMOKU_NNUE_DIR": tmpdir}) as cli:
                cli.send("START 15")
                r, msgs = cli.recv_reply()
                if r != "OK" or not any("Loaded Mix9SVQ NNUE: mix9svqfreestyle_bsmix.bin.lz4" in m for m in msgs):
                    raise AssertionError(f"Piskvork MOMOKU_NNUE_DIR auto-discovery failed: r={r!r} msgs={msgs!r}")
                cli.send("INFO MAX_DEPTH 3", "BEGIN")
                if cli.recv_reply()[0] != "7,7":
                    raise AssertionError("auto-discovery BEGIN failed")
                cli.finish()

        w_dir = Path(weight).resolve().parent
        renju_b = w_dir / "mix9svqrenju_bs15_black.bin.lz4"
        renju_w = w_dir / "mix9svqrenju_bs15_white.bin.lz4"
        if renju_b.is_file() and renju_w.is_file():
            with PiskvorkClient([], env={"MOMOKU_NNUE_DIR": str(w_dir)}) as cli:
                cli.send("INFO RULE 4", "START 15")
                r, msgs = cli.recv_reply()
                if r != "OK" or not any("Loaded Mix9SVQ NNUE (renju):" in m for m in msgs):
                    raise AssertionError(f"Piskvork Renju auto-discovery failed: r={r!r} msgs={msgs!r}")
                cli.send("INFO MAX_DEPTH 3", "BEGIN")
                if cli.recv_reply()[0] != "7,7":
                    raise AssertionError("Renju Piskvork BEGIN failed")
                cli.finish()


if __name__ == "__main__":
    if sys.argv[2:] == ["--check-missing-weight"]:
        with tempfile.TemporaryDirectory() as directory:
            try:
                check(sys.argv[1], str(Path(directory) / "missing-weight.lz4"))
            except WeightLoadError:
                pass  # The NNUEFile command failed before the search loop.
            else:
                raise AssertionError("engine accepted a missing weight")
    else:
        check(*sys.argv[1:])
        check_renju_bench_cli(sys.argv[1])
        check_database_protocol(sys.argv[1])
        check_piskvork_protocol(sys.argv[1], sys.argv[2] if len(sys.argv) >= 3 and sys.argv[2] else None)
        if len(sys.argv) >= 3 and sys.argv[2]:
            check_hugepages_regressions(sys.argv[1], sys.argv[2])
