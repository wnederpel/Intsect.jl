# AGENTS.md — Intsect.jl repo

## Which code is live

**The engine that is up to date and actively worked on is the C++ code in `intsect-cpp/`.**
The Julia code at the repo root (`src/`, `scripts/`, `test/`, package `Intsect`) is legacy
reference only — do not extend or "fix" it as part of engine work; treat `intsect-cpp` as the
source of truth when the two differ. Known differences: C++ scores in integer centipawn-like
units (`Value = i16`, `evaluate_board` returns `lround(score*100)`), has null-move pruning,
aspiration windows and ply-adjusted mate scores; the Julia code uses `Float32`/`Inf32`.

## Test guide

When running the unit tests, you normally can skip the perf test (`intsect-cpp/intsect-test/unit/perft_diff_test.cpp`) because they are quite slow, they will be ran in the CI pipeline. If you made edits to move generation and you want to run these tests you should use a release build for performance.

## Running the arenant (engine-vs-engine strength tests)

The live arenant is the C++ `intsect-arenant` — the Julia `scripts/arenant.jl` and the arenant
instructions in `.github/instructions/testing-algorithms.instructions.md` are legacy, don't
use them. Docs: `intsect-cpp/README.md` → "Arenant: engine-vs-engine matchups". Source:
`intsect-cpp/intsect-arenant/src/main.cpp` (CLI flags) and `src/arenant.cpp` (game loop,
RESULTS format). CI usage: the arenant job in `.github/workflows/ci.yml` (report-only, does
not gate; results uploaded as the arenant-results artifact).

Build (the fast build preset already targets it):

```sh
cd intsect-cpp
cmake --preset fast
cmake --build --preset fast --target intsect-arenant
# binary: intsect-cpp/build/fast/intsect-arenant/intsect-arenant.exe
```

Engines file (YAML; relative entries resolve against the file's own directory). `intsect:`
lists your engines, `existing_engines:` the opponents. Faceoffs: each intsect entry vs the
next one, then the last intsect entry vs every existing engine. Special entries: `latest`
= highest-version `intsect-cli-<version>[.exe]` in that directory; `source` is skipped with
a warning (the C++ arenant only runs external binaries). Engine paths containing `nokamute`
get `bestmove seconds X` instead of `bestmove time 00:00:0X`. To pit a fresh build against
the released engine, write a small file (same trick as CI's generated
`engines/ci-engines.yaml`):

```yaml
# engines/my-engines.yaml
intsect:
  - C:\abs\path\to\intsect-cpp\build\fast\intsect-cli\intsect-cli.exe
existing_engines:
  - latest
```

Full run from the repo root:

```powershell
.\intsect-cpp\build\fast\intsect-arenant\intsect-arenant.exe `
  --engines-file engines\my-engines.yaml `
  --positions-file starting_positions.txt `
  --results-path arenant_results.txt `
  --time-limit 0.025
```

Smaller / quicker runs — combine the caps (`--max-games` counts attempted games, errors
included; each position plays `--reps` games, one per color):

```sh
# smoke test: 5 positions x 2 games at 20 ms/move (~10 games, finishes in seconds/minutes)
... --time-limit 0.02 --max-positions 5 --results-path arenant_results.txt

# short strength check: first 25 positions (~50 games at 50 ms/move)
... --time-limit 0.05 --max-positions 25

# hard cap regardless of positions, e.g. CI-style: stop after 400 games
... --time-limit 0.05 --max-games 400
```

Other flags: `--reps 1` (one game per position), `--debug` (warnings for failed games),
`--full-debug` (prints all engine I/O — very verbose), `-h`. Defaults: `--time-limit 0.05`,
`--max-positions 300`, `--reps 2`, `--max-games 0` (no cap), over the 1000 ten-ply positions
in `starting_positions.txt`.

Note: take the move time-limit into account when designing an algorithm — a smaller time
limit means that move to a shallower depth can be searched, so constant factors in
computation time (like a constant extension of the search depth) may start to dominate.
It's reasonable to adjust such algorithms to be relative to the iterative deepening search
depth.

### Running and inspecting while it runs

Full runs are long (CI allows 360 min for up to 400 games at 0.025 s) — start the arenant as
a background process and poll its output instead of blocking a shell on it.

stdout progress per game: `Position N`, `Starting from <UHP moves>`, `White: A vs Black: B`,
then `=== Game Over ===` + the full UHP game string + `Winner: White (...)` /
`Winner: Black (...)` / `Draw ...` (or `=== Game aborted after 500 moves (forced draw) ===`).

A RESULTS checkpoint block is printed to stdout every 10 positions and a final block per
faceoff; each block is also appended to `--results-path` (the file is truncated when the run
starts, so you can tail it while running). Look for `Games played: x/y`, `Positions played`,
`Errors encountered: n`, per-engine `Wins: w / total (pct%)`, `Draws`, and the ERRORS LOG
(e.g. `Invalid action: '...' not present in valid actions`). Failed games also print
`Warning: Position ..., Game ...` to stderr.

A high Errors encountered means broken games (illegal move, crash, protocol desync), not a
strength signal — fix that first. Small/quick runs are smoke tests for crashes/illegal moves;
for an actual strength comparison use more positions and a higher `--time-limit`.

To inspect a finished game, copy the game string the arenant prints on `=== Game Over ===`
into the CLI: `newgame <game string>`, then `show` (hex board), `undo`, etc. — see the CLI
table in `intsect-cpp/README.md`.

## Repo map (C++ codebase)

`intsect-cpp/` is a CMake 3.24+ project (Clang, C++23; deps fetched via FetchContent:
spdlog, doctest). Presets: `debug` / `fast` / `release` → output in `intsect-cpp/build/<preset>/`.
Build: `cmake --preset debug && cmake --build --preset debug` (from `intsect-cpp/`);
test: `ctest --preset debug`. See `intsect-cpp/README.md` for CLI usage (UHP protocol).

- `intsect-engine/` — the core static lib (`intsect-engine.lib`). Headers in
  `include/intsect/`, sources in `src/` (only `evaluate.cpp`, `search.cpp`, `perft.cpp`,
  `version.cpp`; everything else is header-only):
  - `types.hpp`, `tile.hpp`, `hex_set.hpp` — primitives: 16×16 wrapping hex grid, tiles as
    packed `u8` (bug/color/height/bug-num), `HexSet` bitboard, `Value = i16`.
  - `action.hpp` — `Action{kind: MOVE|CLIMB|PLACEMENT|PASS, from, to, tile}`, compact `u32`.
  - `board.hpp` — `Board`: full game state, `do_action`/`undo` (history stack), zobrist
    hashes, pin computation (`ispinned`, with `move_store`/`pinned_store` caches), game-over
    check (queen surrounded on all 6 sides by any pieces, or 3-fold repetition → draw).
  - `move_generation.hpp` — `get_valid_actions[_into]`, per-bug movement, `update_ispinned_general`.
  - `evaluate.hpp/.cpp` — `evaluate_board(board, search_depth)`: queen safety (ply-ramped
    free spots, enemy/climber neighbors, capped covered-queen penalty, pillbug/mosquito
    bonuses), top-of-hive, piece freedom, pieces-in-hand penalties, late-game queen fillers;
    mate = `CHECK_MATE − search_depth`.
  - `search.hpp/.cpp` — `get_best_action` / `iterative_deepening` / `minimax`: alpha-beta with
    TT (`transposition_table.hpp`, bounds + generation), killer table, TT-move + root
    second-best ordering, null-move pruning (R=3, non-PV depth≥3), aspiration windows, and
    noisy-move quiescence with stand-pat and a depth-dependent cap. TT stores normal results
    and bottom-path depth-0 qsearch results; qsearch depth≥1, game-over/stand-pat early
    returns, and interrupted results are not stored. Depth-0 `PASS` entries stop PV
    extraction quietly.
  - `game_string.hpp` — UHP parse/serialize (`parse_game_string`, `action_from_move_string`,
    `move_string_from_action`).
  - `perft.hpp/.cpp`, `board_visualization.hpp`, `action_debug_string.hpp`, `misc.hpp`, `version.hpp`.
- `intsect-cli/` — UHP engine binary (`intsect-cli.exe`): `info`, `newgame`, `go`, etc.
- `intsect-arenant/` — arena runner (`intsect-arenant.exe`): pits UHP engine binaries against
  each other, see "Running the arenant" above.
- `intsect-tests/` — doctest unit tests (`intsect-tests.exe`), incl. perft diff tests
  (slow, ~20 s each) and `evaluate_test.cpp`.
- `intsect-tools/` — `intsect-tools.exe` with `perft_diff` (cross-checks move generation
  against reference data).
- `intsect-data/` — `positions/dataset.csv` (~140k UHP games with results, used for eval
  experiments), `regressions/`.
- `intsect-docs/` — phase summaries and `CPP_DIALECT.md` (C++23 style used in the project).

Repo-root extras: `engines/` (prebuilt engine binaries + `engines.yaml`), `data/` (eval notes,
`QUIESCENCE_SEARCH_REPORT.md`, book notes), `starting_positions.txt` (1000 ten-ply UHP
positions from the dataset), Julia legacy code (`src/`, `scripts/`, `test/`).

## Conventions

- Match `intsect-docs/CPP_DIALECT.md` (C++23, header-heavy engine, `usize`/`u8`/`i16` aliases,
  `[[nodiscard]]`, designated initializers).
- Keep the engine allocation-free on the hot path: search uses preallocated
  `action_buffers[search_depth + q_search_depth]` and `Board` move/pinned stores;
  `evaluate_board` takes non-const `Board&` because it updates pin caches.
- The qsearch cap grows with `search_depth` while `action_buffers` is sized using
  `MAX_Q_SEARCH_DEPTH`; audit this pairing before very deep searches.
- Use clang format to format the code (see `.clang-format`)



## Cleaning up PRs

When preparing or reviewing a PR, self-review the full diff first:

- Make changes succinct and clear.
- Remove unused stuff: dead code, unused includes, leftover experiment scaffolding, binaries/docs that no longer apply.
- Keep comments to the point: what the code does and why, not bug-history stories or match-result logs.
- Verify the cleaned-up state still builds and passes tests before committing.
- Use clang format to format the code (see `.clang-format`)