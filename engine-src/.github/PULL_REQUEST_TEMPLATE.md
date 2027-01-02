## Summary
<!-- Describe the single, attributable hypothesis and code/parameter change. -->

- **Change type**: `[ ] [feature]` `[ ] [tune]` `[ ] [perf] (NFC)` `[ ] [refactor] (simplify)` `[ ] [bugfix]`
- **Evaluated with**: `[ ] Rapfi Mix9SVQ NNUE` `[ ] Classical`

## Correctness & Bench (Stockfish-style)
<!-- Paste output from `python3 scripts/momoku_tune.py pr-check ...` -->

- **Verify (`ctest` + NNUE tests + protocol smoke + ASan/UBSan)**:
- **Base bench (`depth=12`)**: `nodes=`, `nps=`, `sig=`
- **Cand bench (`depth=12`)**: `nodes=`, `nps=`, `sig=`
- **Paired A/B NPS delta (`bench-ab`, 9 rounds)**:

## Pentanomial SPRT Verification
<!-- Required for functional / simplification changes; omit only for strict NFC `[perf]` or doc-only PRs. -->

### Stage 1: STC (`stc_tune_256.json`)
- Status / LLR / Elo / Pentanomial `[LL, LD, WL/DD, WD, WW]` / Budget:

### Stage 2: Held-out LTC (`ltc_validate_256.json`)
- Status / LLR / Elo / Pentanomial `[LL, LD, WL/DD, WD, WW]` / Time control (e.g. `clock 60+0.6`, scale) / audit:

## Guardrail Checklist
- [ ] Single, attributable change (no unrelated reformatting or mixed features)
- [ ] Did NOT weaken existing `tests/` assertions
- [ ] Did NOT modify frozen opening books in `bench/openings/`
- [ ] Did NOT bump `VERSION`
- [ ] `ltc_validate_256.json` was used ONLY for final validation (not SPSA/fitting)
- [ ] Zero game faults (no illegal moves, timeouts, crashes, or node overruns)
