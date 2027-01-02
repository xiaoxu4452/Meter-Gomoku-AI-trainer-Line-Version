# Momoku Distributed Computing Cluster and Multi-version Championship Guide

`scripts/momoku_cluster.py` is Momoku’s built-in cross-platform distributed evaluation and tournament platform (only relying on Python 3.9+ standard library, no third-party dependencies), supporting **Linux / Windows / macOS** heterogeneous CPU computing nodes to execute together:

1. **Distributed Pentanomial SPRT** (`stc` / `ltc` / `simplify` / multi-threaded `Threads=4`, etc.): Score based on continuous prefix cursor increment (O(1)/pair), lease generation (`lease_epoch`) to prevent cross-writing; after hitting the boundary, enter `draining` to reconcile all in-transit and historical expired leases, and confirm zero crashes/zero timeouts before officially releasing the final conclusion;
2. **Multi-version Championship** (`round-robin` Round Robin/`gauntlet` Challenge): Following the immutable order creation principle of Stockfish Fishtest/OpenBench, the complete 40-bit Git commit SHA and unique NNUE weight SHA-256 of all participating versions are locked when created, supporting simultaneous evaluation of multiple versions, different number of threads (`1T/2T/4T/8T` scalability ladder) or different UCI parameters, real-time calculation **Bradley-Terry Elo Ranking + N×N Cross Win Rate Matrix**;
3. **Simplified indicator synchronization, exception alarms and real-time web dashboard**: Only synchronizes compact game result indicators (~350 B/pair) and abnormal game record slices (`blunder_to_mate` / `deep_blunder_to_mate` / `phantom_win` / `eval_cliff` / `low_clock` scaled according to effective time control), supports offline computing node cleaning and `draw_grace` / `standard_rule` / `renju_rule` Capability negotiation supports `freestyle`, `standard` (long winning streak) and `renju` (black hand ban + black and white double weight) rule tasks and single-node multi-weight mixed running. It has extremely low memory/bandwidth usage and can be directly deployed on a 1-2 core small cloud server.

---

## 1. Start Coordinator on the coordinator server (safe default)

In order to prevent the unauthenticated interface from being exposed to the public network, `server` only listens to the loopback address `127.0.0.1` of the coordinator server by default; if it explicitly listens to a non-loopback address (such as the intranet network card or `0.0.0.0`), a strong key must be configured through `--token` or the environment variable `MOMOKU_CLUSTER_TOKEN`, otherwise the service will refuse to start.

```bash
export MOMOKU_CLUSTER_TOKEN="replace-with-strong-random-token"

# Recommendation 1: Only listen to the coordinator server loopback address, access through HTTPS reverse proxy (Nginx/Caddy) or SSH tunnel
python3 scripts/momoku_cluster.py server \
  --host 127.0.0.1 \
  --port 8765 \
  --db /opt/momoku-cluster/cluster.db
```

- **Access the dashboard and submit tasks from the management end (development machine) through the SSH tunnel** (no need to open the clear HTTP port on the coordinator server public network):
  ```bash
  ssh -N -L 8765:127.0.0.1:8765 user@cluster.example.com
  ```
Then open `http://127.0.0.1:8765/` ' in the management browser to view the real-time dashboard; the dashboard follows the dark theme of  `match_report_template.html` and is automatically refreshed every 4 seconds.
- **Expose remote computing node access through HTTPS reverse proxy**: Reverse proxy `https://cluster.example.com`  to  `http://127.0.0.1:8765`, make sure Bearer Token on the coordinator server and use TLS encrypted transmission throughout the process.

---

## 2. Access cross-platform computing nodes (Workers)

Each computing node starts heartbeat lease renewal immediately after receiving the task (covering the first compilation and NPS probe stages), automatically calculates the node's concurrent slot number `slots = max_threads // job_threads` based on the actual `Threads` of the task, and according to the OpenBench/Fishtest specification, the single-core NPS automatically scales the chess clock `tc_scale` under full load on the node to ensure fair alignment of heterogeneous CPUs; the default compilation concurrency `--build-jobs` also adheres to the `--max-threads` budget. The game results and fault records to be confirmed will be isolated and persisted to `<work-dir>/pending_submits/<server_key>/` according to the coordinator address until the coordinator confirms receipt.

### Linux compute nodes (via HTTPS reverse generation or SSH tunneling)
```bash
export MOMOKU_CLUSTER_TOKEN="replace-with-strong-random-token"
export MOMOKU_NNUE_WEIGHT="/path/to/mix9svqfreestyle_bsmix.bin.lz4"

python3 scripts/momoku_cluster.py worker \
  --server https://cluster.example.com \
  --name linux-worker-1 \
  --preset auto \
  --max-threads 32 \
  --slots 32
```

### Windows Compute Node (MinGW-w64 GCC + Ninja)
```powershell
$env:MOMOKU_CLUSTER_TOKEN = "replace-with-strong-random-token"
$env:MOMOKU_NNUE_WEIGHT = "C:\path\to\mix9svqfreestyle_bsmix.bin.lz4"

python scripts\momoku_cluster.py worker `
  --server https://cluster.example.com `
  --name win-desktop `
  --preset native `
  --max-threads 8 `
  --slots 8
```

- `--preset auto` (default): Windows nodes automatically select `native`, and Linux nodes automatically select `linux-native`.
- `--nnue` (repeatable transmission of multiple weight paths), `--nnue-black`/`--nnue-white` or `--nnue-dir DIR`: supports a single node to mount multiple Mix9SVQ weights such as Freestyle, Standard and Renju black and white dual weights at the same time (`MOMOKU_NNUE_WEIGHT` / `MOMOKU_NNUE_STANDARD_WEIGHT` / `MOMOKU_NNUE_RENJU_BLACK_WEIGHT` + `MOMOKU_NNUE_RENJU_WHITE_WEIGHT` can also be set), `nnue_sha256` or `MOMOKU_NNUE_RENJU_WHITE_WEIGHT` locked by task `(nnue_black_sha256, nnue_white_sha256)` automatically matches, no need to restart the Worker for switching rules.
- `--local-bin label=/path/to/engine`: Used only for explicit external engine tasks (binary digest allowed via `--base-sha256`/`--cand-sha256` or tournament `sha256=<64-hex>`/`sha256:<Platform/Arch>=<64-hex>` bindings when building an order); will not override Git commit locked tasks.
- `--adopt-legacy-spool`: If you upgrade from an old version without isolation directory and `<work-dir>/pending_submits/*.json` has uncommitted historical fault records, an alarm will be printed at startup; point to the original coordinator and explicitly add `--adopt-legacy-spool` to safely migrate and retransmit.

---

## 3. Submit tasks (SPRT / multi-version tournament)

All NNUE tasks are forced to lock the unique weight SHA-256** when creating an order (single weight is automatically calculated through `--nnue-sha256`, `--nnue PATH` or `MOMOKU_NNUE_WEIGHT` / `MOMOKU_NNUE_STANDARD_WEIGHT`; Renju dual weight is automatically calculated through `--nnue-black`/`--nnue-white`, `--nnue-black-sha256`/`--nnue-white-sha256` or `MOMOKU_NNUE_RENJU_BLACK_WEIGHT` + `MOMOKU_NNUE_RENJU_WHITE_WEIGHT`; please submit the classic evaluation `--no-nnue`), and overwriting `NNUEFile`/`NNUEBlackFile`/`NNUEWhiteFile` or `Rule` in `--base-opt`/`--cand-opt` or entrant `opts` is prohibited (the rules are uniformly specified through the top-level `--rule {freestyle,standard,renju}`). When rolling upgrading a multi-rule cluster, **please upgrade the Coordinator first, then the Worker and submitter, and do not roll back the same SQLite database to the old version of Coordinator after creating a Standard/Renju task** (SQLite triggers will prevent the old version of Coordinator from writing the results of missing rules. When the new version starts, it will also review the submitted results of non-Freestyle tasks and automatically mark the contaminated tasks as `INVALID`); Submit `--rule standard` The former client will negotiate the `standard_rule` capability through `/api/health`. Before submitting the `--rule renju` or dual-weighted task, it will also negotiate the `renju_rule` capability and verify the order response echo rules to avoid silent downgrade of the old version of Coordinator.

### 1. Submit distributed SPRT (supports single thread or multi-thread)
```bash
export MOMOKU_NNUE_WEIGHT="/path/to/mix9svqfreestyle_bsmix.bin.lz4"

# Set aside LTC [0, +8], 4-thread evaluation (--base-opt/--cand-opt must not conflict with --threads, and must not overwrite NNUEFile)
python3 scripts/momoku_cluster.py submit-sprt \
  --server https://cluster.example.com \
  --name "smp-fix vs master (LTC 4T)" \
  --preset ltc \
  --base-ref origin/master \
  --cand-ref feat/lazy-smp \
  --threads 4 \
  --hash-mb 64
```

### 2. Submit multi-version tournament / multi-threaded scalability ladder
```bash
export MOMOKU_NNUE_WEIGHT="/path/to/mix9svqfreestyle_bsmix.bin.lz4"

# 4-team configuration round-robin (1T / 2T / 4T / 8T scalable ladder)
python3 scripts/momoku_cluster.py submit-tournament \
  --server https://cluster.example.com \
--name "Lazy SMP Thread Scalability Ladder (10+0.1)" \
  --format round-robin \
  --participant "master-1T|origin/master|Threads=1,Hash=64" \
  --participant "smp-2T|feat/lazy-smp|Threads=2,Hash=64" \
  --participant "smp-4T|feat/lazy-smp|Threads=4,Hash=64" \
  --participant "smp-8T|feat/lazy-smp|Threads=8,Hash=128" \
  --pairs-per-matchup 100 \
  --mode clock --tc 10+0.1 --openings ltc
```

### 3. Inquiry and cancellation
```bash
python3 scripts/momoku_cluster.py status --server https://cluster.example.com
python3 scripts/momoku_cluster.py cancel --server https://cluster.example.com --job-id <JOB_ID>
```

---

## 4. Distributed asynchronous SPSA, automatic promotion pipeline and elastic computing power support

The cluster supports multi-node collaborative execution of parameter tuning and continuous verification (applicable to multiple local hosts or cloud computing nodes that expand and shrink on demand):

### 1. Distributed zero-barrier asynchronous SPSA (`submit-spsa`)
- Support multiple Workers to perform lock-free micro-batch SPSA parameter adjustment on the same group of `SearchParams` at the same time: Coordinator generates Rademacher perturbations in real time based on the latest $\theta$ each time an order is received, and the Worker immediately sends back updates after completing the micro-batch (such as `--pairs-per-batch 2`);
- Coordinator has built-in **Polyak-Ruppert tail segment averaging** (25% updated after default), and the Web dashboard displays parameter normalized convergence curves, tail segment mean/standard deviation and one-click copied C++ `SearchParams` code snippets in real time;
- **Anti-brush points and consistency guardrails**: D4 symmetric deduplication verification is performed on the deployment content when creating an order, and the use of any set aside set `ltc*` or blind test deployment library is strictly prohibited; the `draining` lease reconciliation mechanism is reused in the closing stage to maintain a zero-crash/zero-timeout contract.

```bash
# Execute distributed asynchronous SPSA on the specified parameters. After completion, it will automatically trigger STC with the tail segment averaging parameters -> set aside LTC verification
python3 scripts/momoku_cluster.py submit-spsa \
  --server https://cluster.example.com \
  --name "Renju 150ms SPSA" \
  --rule renju \
  --engine-ref origin/master \
  --nnue-black /path/to/renju_black.bin.lz4 \
  --nnue-white /path/to/renju_white.bin.lz4 \
  --params NNUEValueScale,RazorBase,FutilityBase,LMPDepthCoeff,NNUEPolicyWeight,PolicyLmrBias \
  --mode movetime --movetime 150 --hash-mb 16 \
  --pairs-per-batch 2 --total-batches 2000 \
  --auto-stc --auto-ltc
```

### 2. Automatic promotion pipeline and batch queuing (`--auto-ltc` / `submit-batch`)
- **SPRT automatic promotion**: `submit-sprt --preset stc --auto-ltc ...` idempotently generates a set-aside LTC task (priority `+1`) when STC reaches `H1_ACCEPTED`; `H0_REJECTED`/`INCONCLUSIVE`/`INVALID` will never trigger downstream promotion;
- **Batch Experiment Queue**: Merge multiple groups of SPSA/SPRT/tournament tasks into the queue through one-time verification of JSON list:
  ```bash
  python3 scripts/momoku_cluster.py submit-batch \
    --server https://cluster.example.com \
    --manifest campaign.json \
--dry-run # Pre-verify the submitted payload and then remove it --dry-run to officially join the team
  ```

### 3. High core utilization, fast disconnection recovery and queue idle notification
- **Continuous Slot Replenishment**: After the multi-slot Worker (`slots > 1`) negotiates the `only_job_id` capability through `/api/health`, it will automatically and continuously replenish the same task when a single slot is idle, eliminating the long tail idleness of high-core node batches;
- **Fast recovery of lost node lease**: `server --heartbeat-reclaim-s 180` (default 180 seconds, set `0` to off) automatically recovers the lease of the node with no heartbeat for a long time on the `running` / `paused` task;
- **Queue idle reminder and automatic exit**:
- The top of the Web dashboard displays the queue clearing prompt bar and slot utilization when `ALL_IDLE` and there are still online nodes;
- `server --notify-webhook <URL> --notify-format generic|feishu|dingtalk` sends Webhook notification when the task ends (`JOB_FINISHED`) and the entire queue is cleared (`FLEET_ALL_IDLE`);
- Worker optional `--idle-exit-seconds N` flushes the disk and exits gracefully after the queue has been idle for N seconds.

---

## 5. Flexible volunteer computing power scheduling, automatic suspension and resumption and permission isolation

Applicable to the flexible scheduling scenario of "own computers/desktops + on-demand cloud nodes + volunteer computing power" that allows you to join and exit at any time:

### 1. Automatic pause without CPU, automatic resume with CPU & manual pause/resume
- **Automatically pause and wait (`waiting_cpu`)**: When the task currently has no active lease and the number of online compatible nodes is `0`, the dashboard automatically displays "⏸ Waiting for computing power (automatic pause)" and **freezes the effective computing time (`active_seconds`)**. All completed progress and start-up status are persisted; any compatible CPU node will automatically continue running in seconds as soon as it comes online.
- **Manual Pause/Resume (`pause`/`resume`)**:
  ```bash
  python3 scripts/momoku_cluster.py pause --server https://cluster.example.com --job-id <JOB_ID>
  python3 scripts/momoku_cluster.py resume --server https://cluster.example.com --job-id <JOB_ID>
  ```
During the pause, the games in progress will be completed smoothly and recorded normally (without wasting computing power). Unstarted pre-collection tasks will be immediately returned to the queue and will continue seamlessly after resumption.
- **Elastic Draining Strategy (`--draining-policy elastic`)**:
- Coordinator supports `server --draining-policy elastic` (or adds `--draining-policy elastic` when submitting a single task): after the task crosses the boundary and enters `draining`, the node gracefully exits or goes offline/preemption will no longer judge the entire completed task as `INVALID`, but record the audit count `elastic_reclaimed_leases` and issue the final conclusion normally; **Real engine failures/chess clock violations from trusted nodes are still strictly judged as `INVALID`**.

### 2. Admin / Worker permission isolation and revocable contributor Key
- **Shared read-only Worker Token**: Pass in `--worker-token` (or `MOMOKU_CLUSTER_WORKER_TOKEN`) when starting the Coordinator. Only heartbeat/receive task/result/return lease and weight synchronization are allowed. Calling management interfaces such as order creation, suspension, cancellation, and record deletion will always return `403 Forbidden`.
- **Independent revocable contributor Key (according to contributor ownership + trust rating)**:
  ```bash
#Issue an independent Key (the original text is only displayed once, and only the SHA-256 digest is stored in the library)
  python3 scripts/momoku_cluster.py create-key \
    --server https://cluster.example.com \
    --contributor alice \
    --trust-level community

# View and revoke
  python3 scripts/momoku_cluster.py list-keys --server https://cluster.example.com
  python3 scripts/momoku_cluster.py revoke-key --server https://cluster.example.com --key-id <KEY_ID>
  ```
- When the `trust_level=community` node locally crashes/times out, it will not unilaterally blow up the entire task into `INVALID`. Instead, it will automatically return the game to the queue for recalculation. If the continuous failure reaches the threshold (5 times), the node will be automatically isolated.

### 3. Low-threshold access to daily computers (low priority + optional weight synchronization + two-stage graceful exit)
- Coordinator optional configuration `--weights-dir /path/to/weights` provides a weight list with SHA-256 digest to the authenticated Worker;
- Contributors access directly from their Windows/Linux/macOS computers:
  ```powershell
  $env:MOMOKU_CLUSTER_WORKER_TOKEN = "<WORKER_TOKEN_OR_KEY>"
  python scripts\momoku_cluster.py worker `
    --server https://cluster.example.com `
    --name my-desktop `
    --contributor my-name `
    --max-threads 6 --slots 6 `
    --low-priority `
    --sync-weights
  ```
- `--low-priority`: automatically reduced to low scheduling priority (Windows `BELOW_NORMAL` / POSIX `nice+10`), no lag in daily use;
- `--sync-weights`: Explicitly enable automatic pulling of missing NNUE weights from the current Coordinator and force SHA-256 verification;
- **Two-stage `Ctrl+C`**: Press the first time to wait for the current game to be handed over smoothly and return the remaining tasks, press the second time to exit immediately.
