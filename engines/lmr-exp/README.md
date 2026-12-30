# LMR condition experiment (branch vibe/lmr-experiment-conditions)

Experimental instrumentation for testing **late move reduction (LMR) conditions**.
One release build plays many variants; the variant is selected at runtime by the
`lmr-<variant>` token in the executable's file name (env var `INTSECT_LMR_VARIANT`
overrides it). All `intsect-cli-test-lmr-*.exe` here are byte-identical copies of
`intsect-cpp/build/release/intsect-cli/intsect-cli.exe`.

## Baseline (simple = reconstructed 1.4-test, confirmed by owner)

Search depths are fixed-point quarter-plies (`DEPTH_PLY = 4` units per ply in
`search.hpp`), so LMR can reduce by fractional amounts. In the minimax move loop
(post-`do_action` board state):

- full depth if `action_i <= 5` (prioritized buffer index) or `depth_to_go <= 2` plies
- otherwise `depth_to_go -= 2` (one extra ply reduction) and re-search at full
  depth when the reduced score beats alpha

## Variants (each = baseline + one change)

| file token | idea |
|---|---|
| `simple` | baseline above |
| `loop` | full depth when the move creates a loop: destination has >=2 occupied neighbors at ring indices that are not next to each other (walls off empty space) |
| `elbow` | full depth when the move fills an elbow: destination has **exactly 3** occupied neighbors, all sequential on the ring (concave corner) |
| `notch` | full depth when the move fills a notch: destination has >=2 occupied neighbors, all in one consecutive run (no loop) |
| `bugplace` | full depth for placements of ant / beetle / mosquito only |
| `allplace` | full depth for any placement (test2's placement rule, isolated) |
| `half` | fractional reduction: a reduced move costs **1.5 plies** of `depth_to_go` (fixed-point quarter-ply depths, so fractions accumulate along the path) |
| `threequarter` | fractional reduction: a reduced move costs **1.75 plies** of `depth_to_go` |
| `nopv` | no reduction at PV nodes |
| `queenadj` | full depth when the move lands on / next to the defender's queen |
| `eqclose` | full depth when the defender's queen is placed and has <=2 free neighbors (corrected test2 queen condition) |
| `mqclose` | full depth when the mover's queen is placed and has <=2 free neighbors |
| `noclimb` | full depth for climb actions |
| `nobeta` | skip the fail-high re-search when the reduced score is already >= beta (the node cuts off anyway; trades bound soundness for speed) |
| `combo` | combination of `allplace` + `eqclose`: full depth for any placement AND when the defender's queen is placed with <= 2 free neighbors |
| `twoandahalf` | fractional reduction: a reduced move costs **2.5 plies** of `depth_to_go` (1.5 extra, vs 0.5/0.75 for half/threequarter) |
| `early` | originally: threshold > 2 plies instead of > 3 — now **identical to simple**, since > 2 plies is the global threshold (kept so existing yaml lines keep resolving) |

Ring indices: `all_neighs(loc)` returns neighbors in ring order (E, SE, SW, W, NW, NE);
consecutive indices (mod 6) are mutually adjacent hexes. Conditions are evaluated on
the post-move board; post-move `current_color` is the side to move (defender).

## Running everything in one arenant call

From the repo root (build the arenant first if needed):

```bash
cd intsect-cpp && cmake --preset release && cmake --build --preset release --target intsect-arenant && cd ..
mkdir -p engines/lmr-exp/results
./intsect-cpp/build/release/intsect-arenant/intsect-arenant.exe \
  --engines-file engines/lmr-exp/engines.yaml \
  --positions-file starting_positions.txt \
  --results-path engines/lmr-exp/results/full-run.txt \
  --time-limit 0.05 --max-positions 100 --jobs 4
```

`engines.yaml` has a single `intsect:` entry (the simple baseline); the arenant then
plays it against every `existing_engines` entry sequentially — one faceoff per variant,
100 positions x 4 games (reps=2, both colors) = 400 games per faceoff at 0.05 s/move.
Results are appended to the results file after every faceoff (and every 10 positions),
so the run can be stopped early and still yield partial results. Expect roughly
1.5-2 hours for all 14 faceoffs on a 10-core machine with --jobs 4. Run only ONE
arenant at a time: each engine process holds a 512 MB transposition table.

The owner chose to leave the provided-1.4test identity anchor out of the run
(the binary was removed from this directory); the screening matches below include
the earlier identity result for reference.

## Rebuilding the variant binaries

```bash
cd intsect-cpp && cmake --preset release && cmake --build --preset release --target intsect-cli && cd ..
for v in simple loop elbow notch bugplace allplace half threequarter nopv queenadj eqclose mqclose noclimb nobeta combo twoandahalf early; do
  cp intsect-cpp/build/release/intsect-cli/intsect-cli.exe "engines/lmr-exp/intsect-cli-test-lmr-$v.exe"
done
```

Verify selection with `engines/lmr-exp/intsect-cli-test-lmr-<variant>.exe info`
(prints `id lmr-variant <variant>`).

## Screening results already collected (50 positions, 0.025 s/move, 200 games each)

| variant | score vs simple | LOS (variant > simple) |
|---|---|---|
| loop | 48.2% | 30% |
| elbow | 47.2% | 21% |
| notch | 52.0% | 72% |
| bugplace | 46.6% | ~15% |
| simple vs provided 1.4-test (identity) | 46.9% | noise (reconstruction confirmed correct) |
| simple vs provided 1.4-test2 | 53.4% | 83% |

Note: test2's `enemy_queen_free` uses `free_spots > 5`, which is always false once a
queen is placed (one-hive rule), so LMR effectively never activates in test2 — that
match mostly measures simple-LMR vs no-LMR.

## Cleanup before merging

Delete `intsect-cpp/intsect-engine/include/intsect/lmr_experiment.hpp`,
`intsect-cpp/intsect-engine/src/lmr_experiment.cpp`, the LMR block in
`intsect-cpp/intsect-engine/src/search.cpp`, the info line in
`intsect-cpp/intsect-cli/src/main.cpp`, and this directory; inline the winning
condition set as plain code.
