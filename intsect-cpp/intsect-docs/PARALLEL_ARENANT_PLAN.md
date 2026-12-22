# Parallel Arenant — Implementation Plan

Status: **implemented (v1, option A)** on branch `vibe/parallel-arena-4-threads` —
`--jobs N` / `-j N` (default 4, owner request; 1 = the previous sequential behavior,
bit-for-bit), worker pool inside `faceoff`, per-game engine process pairs, per-game
log buffers printed on completion under an IO mutex, results merged in task order,
exact `--max-games` via atomic reservation, unit tests in
`intsect-tests/unit/arenant_test.cpp`. See section 8 for measured notes. Companion to
[PARALLEL_SEARCH_DESIGN.md](PARALLEL_SEARCH_DESIGN.md) (that one parallelizes the search inside
one engine process; this one parallelizes the arenant across games/processes).

## TL;DR

Games in the arenant are **embarrassingly parallel**: each game is two engine processes talking
UHP over pipes plus a small in-process `Board` for adjudication. Nothing is shared between games
except the results counters and stdout. So the plan is: keep faceoffs sequential, but run the
games *within* a faceoff on a worker pool (`--jobs N`), where each game spawns its own pair of
engine processes, plays to completion, and reports into a per-worker result slot that is merged
**in task order** at the end — so output and the results file stay deterministic in structure.
Default `--jobs 1` preserves today's behavior exactly.

## 1. Current architecture (what we're changing)

`intsect-cpp/intsect-arenant/`:

- `run_arena(options)` (`src/arenant.cpp`): parses `engines.yaml`, then runs `faceoff(...)`
  **sequentially** for each engine pair (intsect chain + existing engines vs latest).
- `faceoff(e1, e2, options)`: spawns **one pair of persistent engine processes**, then loops
  `positions × reps` calling `play_one_match(..., &proc1, &proc2)`, swapping colors between the
  two reps. Prints progress lines and a RESULTS checkpoint every 10 positions; appends the final
  RESULTS block to `--results-path`. Enforces `--max-games` via a `cap_reached()` lambda on
  `total_games + errors`.
- `play_one_match(e1, e2, time_limit, position, debug, proc1, proc2)`: if procs are null it spawns
  and owns them (shutdown before return); sends `newgame <game_state>`, then loops
  `bestmove` → parse → `do_action` on two in-process boards → `play <move>` to both engines,
  until `boards[0].gameover` (winner from `boards[0].victor`) or 500 moves (draw). Prints game
  progress straight to `std::cout`; warnings go to `std::cerr` from `read_until_ok` /
  `read_bestmove`.
- `Process` (`process.hpp/.cpp`): self-contained child-process wrapper (pipes + one background
  reader thread per process, `read_line` with timeout). **No global/static state** — many
  concurrent instances are safe. Already links `Threads::Threads`.
- CLI (`src/main.cpp`): `--engines-file`, `--positions-file`, `--results-path`, `--time-limit`,
  `--max-positions`, `--reps`, `--max-games`, `--debug`, `--full-debug`.

### Why per-game process pairs

UHP is stateful per pipe (`newgame` resets it, but two concurrent games can't share one pipe),
so a concurrently-played game needs its own two engine processes. `play_one_match` already
supports owning its processes (`proc1_in/proc2_in == nullptr` → spawn + shutdown internally), so
the v1 plan reuses that path unchanged.

## 2. Options considered

| Option | Idea | Verdict |
|---|---|---|
| **A. Game-level worker pool, per-game process spawn** | Build the full task list (position × rep × color assignment); `jobs` threads pull tasks via an atomic counter; each task spawns 2 fresh engines | **Recommended for v1.** Simplest, failure-isolated (one crashed engine = one error entry, not a poisoned faceoff), exact `--max-games` via atomic reservation. Spawn cost ~50–200 ms/engine vs multi-second games — <5% overhead at default time limits |
| **B. Worker pool with persistent engine pairs** | Each worker owns one long-lived pair of processes and plays many games on it (like today's faceoff, but ×N workers) | v2 optimization if spawn overhead shows up in measurements (short `--time-limit`, e.g. CI's 0.02 s). Needs respawn-on-crash logic |
| **C. Parallel faceoffs** | Run several `faceoff()` calls concurrently | Only helps when many engine pairs exist; results-file appends need a mutex. Faceoffs stay sequential in v1 |
| **C'. Process-level slicing (zero code)** | Run N arenant processes, each with a slice of the positions file | Coarse fallback for very many cores; no shared results aggregation; keep as a note, not the plan |

## 3. Design

### 3.1 CLI / options

- Add `--jobs N` (alias `-j N`) to `ArenaOptions` as `int jobs = 1;`.
  - `1` = current sequential behavior, bit-for-bit.
  - Default when flag absent: keep `1` for CI safety, or `min(hardware_concurrency, 8)` —
    decide when wiring CI; the workflow currently calls arenant without `--jobs`.
  - Env override `INTSECT_ARENANT_JOBS` optional.

### 3.2 Task model

```cpp
struct GameTask {
    size_t position_index;   // index into positions
    int rep;                 // rep index within the position
    bool engine1_is_white;   // false for the swapped-color game
};
```

`faceoff` builds `std::vector<GameTask>` exactly in today's iteration order
(position 0..n-1, rep 0..reps-1, game 1 then game 2), so merging in task order reproduces the
sequential output structure.

### 3.3 Parallel execution inside `faceoff`

```cpp
Results faceoff(e1, e2, options) {
    tasks = build_tasks(...);                       // as today
    atomic<size_t> next_task{0};
    atomic<size_t> attempted{0};                    // for --max-games reservation
    vector<PerGameResult> slots(tasks.size());      // one slot per task: MatchResult + log buffer

    auto worker = [&](size_t worker_id) {
        while (true) {
            if (options.max_games > 0 && attempted.fetch_add(1, relaxed) >= max_games) break;
            size_t t = next_task.fetch_add(1, relaxed);
            if (t >= tasks.size()) break;
            slots[t] = play_one_match(..., nullptr, nullptr, /*log into slot*/);
        }
    };
    // spawn options.jobs-1 threads + run worker(0) on the calling thread; join all

    // merge slots in task order into Results + errors_log (deterministic)
    // print final RESULTS block; append to results_path; done
}
```

- **`--max-games` exactness**: reserve a slot with `attempted.fetch_add` *before* playing, so the
  cap counts attempted games exactly like today, with no overshoot from in-flight games.
- **Aggregation**: each task writes only its own `slots[t]` — no locks on the hot path. Merging
  in task order at the end gives deterministic errors log and counters. `positions_played` =
  highest position index with a completed-or-attempted game, computed after the merge.
- **Checkpoints**: instead of "every 10 positions", print the RESULTS block every
  `20 × jobs` completed games (under the IO mutex), from a merged-so-far snapshot.

### 3.4 Output / logging (the main thread-safety work)

Today `play_one_match`, `read_until_ok`, `read_bestmove` print directly to `std::cout` /
`std::cerr`. In parallel mode that interleaves. Plan:

- Give `play_one_match` (and the read helpers) an optional sink: e.g.
  `std::function<void(const std::string&)> log` or simply a `std::ostream* out` (default
  `&std::cout` / `&std::cerr` to keep current signatures working for the unit tests).
  In parallel mode each game logs into its own `std::ostringstream` stored in the slot; the
  worker prints the buffer under a global `std::mutex io_mutex` with a `[game <pos>/<rep>]`
  prefix when the game finishes (or only when `debug`/`full_debug` is on — otherwise stay quiet
  except errors, matching today's default noise level).
- Warnings on timeout (`std::cerr` in read helpers) get the same treatment: route through the
  per-game sink; the merge step re-emits them in task order.

### 3.5 Process lifecycle per game

v1 uses `play_one_match(..., nullptr, nullptr)`: spawn → greet → play → `shutdown_engine` in the
destructor path, exactly as the current spawn-owning call sites do. `Process` is per-instance
thread-safe (verified: no statics in `process.cpp`; each instance has its own reader thread), so
`2 × jobs` concurrent engine processes are fine. Zombie/cleanup handling is unchanged
(`shutdown(2.0)` then kill).

### 3.6 Interaction with the Lazy SMP search work

Core budget: `jobs × per-engine-threads ≤ physical cores`. Document in README:
when engines are run with `threads T` (see PARALLEL_SEARCH_DESIGN.md), set
`--jobs ≈ hardware_concurrency / T`. Optionally add a `threads:` hint per entry in
`engines.yaml` later; not needed for v1.

## 4. Correctness notes

- **Scheduling-independence**: every game runs in its own processes against its own in-process
  boards, so a game's outcome cannot depend on which worker ran it or what ran concurrently.
  (Engines are time-limited, so they're not bit-deterministic even today — unchanged.)
- **Deterministic reporting**: merging per-task slots in task order reproduces the sequential
  errors log and counters exactly in structure.
- **Failure isolation**: a spawn failure / crash / timeout in one game yields one `errors` entry;
  other games and workers are unaffected. This is strictly more robust than today, where a dead
  persistent process poisons the rest of the faceoff.
- **Results file**: faceoffs remain sequential, so appends to `--results-path` stay ordered per
  faceoff; only one RESULTS block per faceoff is written, as today.

## 5. Testing & measurement plan

- **Unit tests** (`intsect-tests/unit/arenant_test.cpp`, doctest, no processes needed):
  - `build_tasks` produces the exact position × rep × color-swap sequence and count
    (`n_positions × reps × 2`).
  - max-games reservation: with a stub player, `jobs=8, max_games=5` attempts exactly 5 games.
  - merge-in-order: slots filled out of order merge into the same `Results`/errors log as
    sequential fill.
  - existing pure-helper tests keep passing (parse/format functions untouched).
- **Integration** (manual / CI job):
  - `intsect-arenant --engines-file ../engines/engines.yaml --positions-file
    ../starting_positions.txt --max-positions 4 --max-games 8 --jobs 1` vs `--jobs 4`:
    same games attempted, same RESULTS block format, no garbled/interleaved output lines.
  - Failure injection: one engine entry pointing at a nonexistent binary → errors counted,
    remaining games complete, exit code unchanged.
  - `ctest --preset debug` green (arenant tests included).
- **Performance**: wall time for a fixed set (e.g. `--max-positions 20 --reps 2`, 40 games) at
  `--jobs 1/2/4/8` with `--time-limit 0.05`; expect near-linear up to physical cores, then flat.
  Also measure spawn overhead share at `--time-limit 0.02` (CI setting) to decide if v2
  (persistent per-worker processes) is worth it.

## 6. Implementation checklist (file by file)

1. `include/intsect_arenant/arenant.hpp`
   - `ArenaOptions` += `int jobs = 1;`
   - new `struct GameTask` + `struct PerGameResult { MatchResult result; std::string log; };`
   - `std::vector<GameTask> build_game_tasks(size_t n_positions, int reps);`
   - `play_one_match(...)` gains an optional log sink parameter (default = current stdout
     behavior, so existing callers/tests are untouched); same for `read_until_ok` /
     `read_bestmove` warning output.
   - `Results faceoff(...)` keeps its signature; internally branches on `options.jobs`.
2. `src/arenant.cpp`
   - implement `build_game_tasks`, the worker-pool body of `faceoff` (atomic counters, per-task
     slots, `std::thread` join), in-order merge, checkpoint printing under an IO mutex.
   - sequential path (`jobs == 1`) stays the current code path.
3. `src/main.cpp`: parse `--jobs` / `-j` (+ usage text).
4. `intsect-arenant/CMakeLists.txt`: already links `Threads::Threads` — no change expected.
5. `intsect-tests/unit/arenant_test.cpp`: add the unit tests from §5.
6. `intsect-cpp/README.md`: document `--jobs`, the core-budget rule vs engine `threads`, and the
   v2 persistent-process idea.

## 7. Risks & mitigations

- **Interleaved stdout** → per-game log buffers + one IO mutex; verified by the integration test
  (every output line must carry its game tag in debug mode).
- **Spawn overhead at tiny time limits** → measure at 0.02 s; if >10% of wall time, implement
  option B (persistent per-worker engine pairs with respawn on crash).
- **Oversubscription with multithreaded engines** → document `jobs × threads` rule; consider an
  `engines.yaml` `threads:` hint later.
- **--max-games semantics drift** → atomic reservation before play keeps it exact; unit-tested.
- **CI flakiness** → keep default `jobs = 1` unless the workflow opts in; arenant in CI is
  report-only, but keep it stable.
- **Windows CI** → `CreateProcess` per game is fine; `Process::shutdown` already handles kill.
  Watch for handle leaks across hundreds of games (each game opens/closes 2 processes — verify
  `~Process` closes everything; it does today for the spawn-owning path).

## 8. Implementation notes (v1, measured 2026-12 on the dev laptop, 10C/12T)

- **Deviation from §3.1**: default `jobs = 4` (owner request) instead of 1. The CI workflow
  does not pass `--jobs`, so the report-only CI arenant job now runs 4 parallel games.
- **Bug fix along the way**: the sequential `planned_games` display denominator was
  `n × reps` while the loop plays 2 games per rep (both colors); fixed to `n × reps × 2` so
  `--jobs 1` and `--jobs N` report the same totals.
- **Verified**: `ctest --preset debug` 93/93 (perft diffs skipped locally); jobs 1 vs 4 play
  the same number of games with the same RESULTS structure; `--max-games 3` with 4 workers
  over 8 planned tasks attempts exactly 3; failure injection (nonexistent engine binary)
  counts one error per affected game, other games complete, exit code 0.
- **Scaling** (release-built engines, 20 games = 5 positions × 2 reps, 0.02 s/move, mean of
  2 runs): jobs 1/2/4/8 → 16.1 / 11.6 / 7.6 / 7.0 s wall. Sublinear beyond 4 jobs; at
  0.02 s/move ~0.33 s/game (~40% of per-game wall) is spawn + 512 MB TT clear on `newgame`,
  which is the case §7 flags for v2 (option B, persistent per-worker engine pairs).
- **Engine time control (found while measuring)**: debug and `fast` (RelWithDebInfo) engine
  builds compile in TRACE-level logging; after every move the engine scans the full 512 MB TT
  for the fullness log line — a constant ~43 ms overshoot per move at every limit
  (0.01–0.5 s), so at 0.01–0.02 s limits each move really takes 53–62 ms. Release builds
  (`SPDLOG_ACTIVE_LEVEL=OFF`) measured exact (0.000 s overshoot). Arenant matches should
  always use release-built engines; noted in `intsect-cpp/README.md` and the `engine-perf`
  skill. `newgame` pays ~37 ms (TT clear) in all builds.
