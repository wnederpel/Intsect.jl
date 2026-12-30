# LMR engines (branch vibe/lmr-experiment-conditions)

The late move reduction (LMR) experiment concluded: the **queenadj** condition
won and is now the engine's built-in policy, hardcoded in
`intsect-cpp/intsect-engine/src/search.cpp` (helpers `defender_queen_loc` /
`lands_on_or_next_to_queen`). The runtime variant switch
(`lmr_experiment.hpp/.cpp`, filename tokens, `INTSECT_LMR_VARIANT`) is removed;
this directory holds a single binary, `intsect-cli-test-lmr-queenadj.exe`, a
copy of `intsect-cpp/build/release/intsect-cli/intsect-cli.exe`.

## Built-in LMR policy

Search depths are fixed-point quarter-plies (`DEPTH_PLY = 4` units per ply in
`search.hpp`). In the minimax move loop (post-`do_action` board state):

- full depth if `action_i <= 5` (prioritized buffer index) or
  `depth_to_go <= 2` plies, or the move lands on / next to the defender's
  queen (post-move `current_color` is the defender)
- otherwise `depth_to_go -= 3 plies` (`LMR_COST = 12` quarter-plies) and
  re-search at full depth when the reduced score beats alpha

## Experiment history (kept for reference)

Screening results (50 positions, 0.025 s/move, 200 games each, vs the plain-LMR
"simple" baseline):

| variant | score vs simple | LOS (variant > simple) |
|---|---|---|
| loop | 48.2% | 30% |
| elbow | 47.2% | 21% |
| notch | 52.0% | 72% |
| bugplace | 46.6% | ~15% |
| simple vs provided 1.4-test (identity) | 46.9% | noise (reconstruction confirmed correct) |
| simple vs provided 1.4-test2 | 53.4% | 83% |

Owner's full runs (100 positions, 0.05 s/move): global changes propagated
during the experiment — LMR turns on at depth_to_go > 2 plies, reduced moves
cost 3 plies. Final head-to-head, simple vs queenadj (223 clean games):
simple 92 (41.3%), queenadj 118 (52.9%), draws 13 (5.8%). eqclose was close
behind queenadj; nobeta was not good.

Old variant binaries (simple, loop, elbow, ...) remain available in git
history, e.g. `git show d099729:engines/lmr-exp/intsect-cli-test-lmr-simple.exe`.
Note: matches run before commit f947e72 used board code with the underworld
overflow / height-drift bugs (errored games were excluded by the arenant; see
commit f947e72's message).

## Rebuilding the binary

```bash
cd intsect-cpp && cmake --preset release && cmake --build --preset release --target intsect-cli && cd ..
cp intsect-cpp/build/release/intsect-cli/intsect-cli.exe engines/lmr-exp/intsect-cli-test-lmr-queenadj.exe
```

## Running a match

See the header comment in `engines.yaml` for the full arenant command. Run only
ONE arenant at a time: each engine process holds a 512 MB transposition table.
