# AGENTS.md — Intsect.jl repo

## Which code is live

**The engine that is up to date and actively worked on is the C++ code in `intsect-cpp/`.**
The Julia code at the repo root (`src/`, `scripts/`, `test/`, package `Intsect`) is legacy
reference only — do not extend or "fix" it as part of engine work; treat `intsect-cpp` as the
source of truth when the two differ. Known differences: C++ scores in integer centipawn-like
units (`Value = i16`, `evaluate_board` returns `lround(score*100)`), has null-move pruning,
aspiration windows and ply-adjusted mate scores; the Julia code uses `Float32`/`Inf32`.

## Test guide

When running the unit tests, you normally can skip the perf test (`intsect-cpp/intsect-test/unit/perft_diff_test.cpp`) because they are quite slow, they will be ran in the CI pipeline. 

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
  - `evaluate.hpp/.cpp` — `evaluate_board(board, search_depth)`: queen safety (free spots,
    enemy/climber neighbors, covered-queen penalty, pillbug/mosquito bonus), top-of-hive,
    piece freedom, pieces-in-hand penalties; mate = `CHECK_MATE − search_depth`.
  - `search.hpp/.cpp` — `get_best_action` / `iterative_deepening` / `minimax`: alpha-beta with
    TT (`transposition_table.hpp`, bounds + generation), killer table, TT-move + root
    second-best ordering, null-move pruning (R=3, non-PV depth≥3), aspiration windows.
    Leaf: `depth_to_go <= 0 || gameover → evaluate_board` (no quiescence search yet).
  - `game_string.hpp` — UHP parse/serialize (`parse_game_string`, `action_from_move_string`,
    `move_string_from_action`).
  - `perft.hpp/.cpp`, `board_visualization.hpp`, `action_debug_string.hpp`, `misc.hpp`, `version.hpp`.
- `intsect-cli/` — UHP engine binary (`intsect-cli.exe`): `info`, `newgame`, `go`, etc.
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
  `action_buffers[search_depth]` and `Board` move/pinned stores; `evaluate_board` takes
  non-const `Board&` because it updates pin caches.
- Run `ctest --preset debug` after engine changes (perft diffs are the safety net).
