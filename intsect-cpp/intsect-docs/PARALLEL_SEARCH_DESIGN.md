# Parallel Search — Actionable Implementation Plan

Status: **design ready for phased implementation; no parallel-search code changed yet**. Scope:
`intsect-cpp/` engine, CLI, arenant configuration, tests, and documentation.

This document replaces the earlier research proposal with the decisions and implementation stages
agreed with the owner. Research alternatives and possible future extensions are retained at the end.
Paths are relative to `intsect-cpp/` unless they begin with `.github/` or `engines/`.

## User note

Currently there are move / pinned stores in the board representation. Any such cache must move out of the board so that we can effectively have multiple instances of the board. This note is not yet incorporated into the document below.

## TL;DR

- Use **Lazy SMP**: one main search thread plus independent helper searches, separate `Board` and
  heuristic state per thread, and one shared transposition table (TT).
- Keep the current **10-byte TT entries / 3 entries per 32-byte cluster** in v1. The owner selected
  **Stockfish-style racy access**, not atomic entries. Remove mutable references from the public TT
  interface and move replacement/write logic into a TT-owned store operation.
- **Spawn helpers per search** in v1. Keep the worker entry point and search state independent of
  thread lifetime so a persistent pool can replace the spawning layer later.
- Start with **identical helpers** to establish correctness and a performance baseline. Add
  deterministic depth skipping as a separate measured stage.
- The **main thread only** owns the clock, completed-iteration results, returned move, and logging.
  Helpers contribute through the TT; their own results are discarded.
- Preserve the **current clock-check locations** in v1. Do not add fixed-depth search or node-based
  clock amortization yet.
- Add CLI `--threads all|half|quarter|N`. The default is **all logical CPUs minus 2, minimum 1**.
  Fresh Intsect entries in normal and CI arenant YAML use `--threads 3`; the special acceptance
  match uses explicit 1 vs 4 threads.
- Acceptance is a **400-game, 50 ms/move, release-build 1-vs-4 arenant match**. Report the raw
  result to the owner, who will judge strength; do not add confidence-interval or SPRT tooling.

## 1. Verified current architecture

### 1.1 Search

Relevant files: `intsect-engine/include/intsect/search.hpp` and
`intsect-engine/src/search.cpp`.

- `get_best_action(Board&, float, TranspositionTable&)` calls timed iterative deepening and then
  checks the returned action against the legal actions on the original board.
- Search is time-driven only. There is no fixed-depth parameter and no `go` command.
- `MinimaxSharedData` currently combines:
  - shared-worthy state: TT reference and deadline;
  - per-thread state: action buffers, killers, root second-best move, and `times_up`.
- `minimax()` already contains quiescence search, null-move pruning, TT-move and killer ordering,
  and root aspiration windows. These are existing behaviors to preserve, not features to redesign
  as part of parallelism.
- Mate scores are converted to/from ply-relative TT scores. Preserve this property when sharing
  entries between threads at different depths.
- `evaluate_board` updates pin caches on its `Board`; each worker therefore needs its own board.
- Clock checks are not literally at every function entry. Leaf, game-over, and some TT-cutoff paths
  return earlier. Ordinary internal nodes reaching `times_up(shared_data.deadline)` in `minimax()`
  (just before move generation) call `steady_clock::now()` on every visit; `iterative_deepening()`
  also checks the clock after each aspiration search and at the end of each root iteration. There is
  no node-count throttle.
- Aspiration-window growth used `std::max(..., MAX_SCORE)` until 2026-12-28, which jumped to a full
  window after the first fail; it is now `next_aspiration_delta()` in `search.hpp`. Phase 0 baselines
  must be captured after that fix.

### 1.2 Transposition table

Relevant file: `intsect-engine/include/intsect/transposition_table.hpp`.

- Entries are 10 bytes; three entries plus padding form a 32-byte cluster.
- A probe checks the existing 16-bit key, but all fields are non-atomic.
- `ProbeResult` contains a mutable `TTEntry&`. Although `overwrite*` methods already exist, search
  invokes them through that reference after the probe, so another thread could replace the slot
  between the read and write.
- `is_empty()`, `expand()`, replacement decisions, occupancy, and fullness read multiple fields.
  A matching 16-bit key does not prove that all fields came from one version of an entry.
- `generation` is currently plain data. It must be advanced before workers start and must not be
  advanced independently by helpers.

### 1.3 CLI and arenant

Relevant files: `intsect-cli/src/main.cpp`, `intsect-arenant/include/intsect_arenant/arenant.hpp`,
`intsect-arenant/src/arenant.cpp`, and `.github/workflows/ci.yml`.

- `EngineState` owns the board and one 512 MB TT. The CLI currently parses `bestmove` with a time
  limit; it does not parse `go` or a thread option.
- CLI `main()` currently joins command-line arguments into UHP commands. Startup option parsing
  must happen before that joining logic.
- Arenant defaults to `--jobs 4`. `EngineSpec.cmd` already supports an argument vector, but
  `parse_engine_entry()` currently treats a normal YAML entry as one executable path.
- CI generates a fresh-engine YAML entry and runs a report-only, maximum-400-game match at
  **25 ms/move** on a GitHub-hosted Windows runner. It does not pass `--jobs`, so the arenant default
  of 4 parallel games applies. The separate parallel-search acceptance match below uses 50 ms/move.
- Release builds are required for meaningful matches. Repo measurements found roughly 43 ms of
  logging-related overshoot per move in debug/fast builds.

## 2. Locked design decisions

| Decision | v1 choice | Consequence |
|---|---|---|
| Parallel algorithm | Lazy SMP | No YBWC, ABDADA, DTS, or root splitting in v1 |
| TT layout | Keep 10-byte entries, 3 per 32-byte cluster | No capacity change or cache-line repack in v1 |
| TT concurrency | Owner-selected Stockfish-style racy access | Intentional C++ data-race/undefined-behavior risk is accepted and documented; this is not a thread-safety guarantee |
| TT interface | Copied probe data plus slot identity; TT-owned `store()` | No mutable `TTEntry&` escapes; replacement logic moves into the TT |
| Key validation | Retain the existing 16-bit key | No new key scheme in v1; residual torn/collision risk remains |
| Thread lifetime | Spawn `threads - 1` helpers per search and join before return | Simplest lifetime; persistent pool is a later replacement of the lifecycle layer |
| Initial diversity | Identical root and depth sequence for every worker | Establishes a correctness/performance baseline before tuning |
| Next diversity step | Deterministic Stockfish-style depth skipping | Implement and measure separately after the identical-helper baseline |
| Returned move | Main thread’s last completed iteration only | Helper results are discarded; no result-combination protocol in v1 |
| Clock | Main thread reads the clock at existing check locations; helpers poll atomic stop | No every-1024-nodes optimization in v1 |
| Fixed depth | Excluded | No bit-for-bit fixed-depth best-move regression promise |
| CLI default | `max(1, logical CPUs - 2)` | Interactive defaults can oversubscribe parallel arenant games; explicit YAML values are required |
| Normal and CI YAML | Fresh Intsect entries use `--threads 3` | Older/external engines receive the flag only if their own CLI supports it |
| Acceptance match | 1 vs 4 threads, 400 games, 50 ms/move, release builds | Raw arenant result goes to the owner; no automated strength statistic |

### Deliberate racy-TT deviation

The owner chose Stockfish-style racy TT access to minimize v1 layout and atomic-work complexity,
knowing that non-atomic concurrent reads/writes are undefined behavior in C++. The risk is isolated
in `transposition_table.hpp`; the rest of search uses copied probe data and a TT-owned store API.
This is accepted technical debt, not a claim that the TT is thread-safe. Stress tests and legal-move
validation reduce exposure but cannot prove absence of rare corruption. A validated-atomic
implementation remains the primary TT extension.

## 3. Target architecture

### 3.1 Search API and state

Add a params object without adding fixed-depth mode:

```cpp
struct SearchParams {
    unsigned threads = 1;
};
```

Keep the existing C++ `get_best_action(...)` overload as a thin `threads = 1` wrapper for current
library callers. The **CLI** resolves its own default to all-minus-2 and passes an explicit value;
these two defaults are intentionally different.

Split state into plain structs, following `CPP_DIALECT.md`:

- `SearchShared`: TT reference and `std::atomic<bool> stop`.
- `ThreadSearchData`: root `Board` copy, action buffers, killers, root second-best, aspiration/PV
  state, thread index, `is_main`, and a per-thread node counter.
- Main-only data: deadline and final result. Do not make the deadline shared mutable state.
- Aggregate per-thread node counters after joining rather than adding an atomic increment to every
  node.

Use a plain `SearchSession` plus a `run_worker(session, slot)` entry point. The session owns shared
state and worker slots; the worker function contains iterative deepening. Lifecycle code sits outside
that function:

- v1 `run_spawned(...)`: allocate all slots, spawn helpers, run slot 0 on the calling thread, join.
- Future `run_persistent(...)`: reuse the same session and worker entry point with a condition-variable
  scheduler.

Do not introduce virtual interfaces or inheritance; `CPP_DIALECT.md` forbids them. Preallocate worker
state before launching threads and keep the hot path allocation-free. If thread-creation failure
handling would require `try`/`catch` in engine code, stop and record a separate dialect exception
before implementing it.

### 3.2 TT contract

Keep the current layout and replacement policy, but change the interface shape to approximately:

```cpp
struct TTSlot {
    usize cluster_index;
    u8 entry_index;
};

struct ProbeResult {
    TTData data;  // copied, not a reference into the table
    TTSlot slot;
    bool hit;
};

ProbeResult probe(u64 hash);
void store(TTSlot slot, TTData new_data);
```

`store()` owns the current `overwrite_if_better` decision and re-reads the slot immediately before
replacement/writing. A concurrent replacement can still make the slot stale; last-writer-wins and
torn-entry risk are part of the accepted racy design.

Two implementation requirements keep the racy design from being worse than necessary:

- `probe()` copies each 10-byte entry **once** into a local and performs the empty check, key check,
  and `expand()` on that copy. The current code reads `is_empty()`, `key`, and `expand()` from the
  live entry separately, so under concurrency they can observe different versions.
- `store()` re-scans the 3 entries of the cluster for a matching key and writes there if found,
  falling back to the probed slot otherwise. Without this, two threads that both missed can place the
  same position in two different slots of one cluster, and `probe()` returns whichever comes first.

Torn entries can still produce a wrong score/bound for a matching key. The TT move is already
checked for legality before use, and the root never takes a TT cutoff, so a torn entry cannot make
the engine return an illegal move; it can only mislead a subtree's score.

Lifecycle rules:

1. Main calls `TT.new_search()` once before launching helpers.
2. Workers use the generation captured for that search; helpers never advance it.
3. `clear()` runs only when no search is active.
4. Fullness/occupancy scans run after all workers join.
5. PV extraction and logging remain main-thread-only and retain legal-action checks. Fullness logging
   moves to the post-join point.

### 3.3 Search and stop semantics

- Give every worker, including the main worker, its own root `Board` copy.
- Main advances the TT generation, releases workers, and runs the current iterative-deepening logic.
- At existing minimax clock-check locations, main reads the clock and publishes `stop`; helpers load
  `stop` at corresponding locations. Workers also check stop between root iterations.
- Only fully completed main-thread iterations update the returned best action/score.
- On stop, main sets the flag, joins every helper, and only then performs final TT scans, output, and
  the existing legal-move fallback on the original board.
- Helpers never log, print PVs, visualize boards, or return a candidate for final selection.
- Phase 4 runs identical helpers. Phase 5 changes only helper depth scheduling.

### 3.4 Thread-count option

Add a startup option to `intsect-cli`:

```text
--threads all
--threads half
--threads quarter
--threads N
```

Let `H` be `std::thread::hardware_concurrency()` (logical CPUs, not guaranteed physical cores):

| Input | Resolved count |
|---|---|
| omitted | `max(1, H - 2)`, with `H = 0` resolving to 1 |
| `all` | `max(1, H)` |
| `half` | `max(1, floor(H / 2))` |
| `quarter` | `max(1, floor(H / 4))` |
| `N` | Explicit positive integer; no automatic cap in v1 |

Zero, negative, malformed, or unknown values fail startup with a usage message. Put resolution in a
pure function with the reported CPU count injected so tests do not depend on the host machine. Use
signed or otherwise widened arithmetic for the default so unsigned `H - 2` cannot underflow.

The starting core-budget guideline remains `arenant jobs × engine threads ≤ physical cores`.
The new default does not enforce that budget: on a 12-thread OS report it resolves to 10 per engine.
This is why normal and CI YAML entries explicitly select 3 and why acceptance matches select their
own values.

### 3.5 Arenant YAML arguments

Extend normal engine entries to quote-aware command lines so the same binary can appear with
different configurations:

```yaml
intsect:
  - '/path/to/intsect-cli --threads 1'
  - '/path/to/intsect-cli --threads 4'
```

Normal fresh-Intsect configuration and generated CI configuration use `--threads 3`; the acceptance
YAML deliberately overrides that with 1 and 4. Preserve relative-path resolution, executable names,
and `latest`. The legacy `intsect <folder>` (JuliaC bundle) form does not need to be preserved; it
may be removed (see Phase 3). Add malformed-quote and paths-with-spaces tests.

`--threads` is Intsect-specific, not universal UHP. Do not add it to nokamute or another external
engine unless that engine’s own CLI supports the same option; per-entry arguments allow each engine
to differ. Existing released Intsect binaries must remain unchanged unless support is verified.

## 4. Implementation stages

### Phase 0 — Capture the single-thread baseline

Tasks:

1. Record the base commit and build debug/release configurations.
2. Run existing tests, skipping slow perft diffs locally:

   ```bash
   cd intsect-cpp
   cmake --preset debug
   cmake --build --preset debug
   ctest --test-dir build/debug -LE perft --output-on-failure
   cmake --preset release
   cmake --build --preset release
   ```

3. Select representative positions from `starting_positions.txt` and `intsect-data/regressions/`.
4. Record current 50 ms search behavior: legal move, completed depth, elapsed time, score, TT
   fullness, and any available hit/cutoff counters. Repeat runs because time-based search is not
   bit-deterministic.

Exit criteria: existing tests pass and a written baseline exists. Do not require identical best moves
across timed runs.

### Phase 1 — Refactor the TT without changing its layout

Files: `transposition_table.hpp`, `search.cpp`, `intsect-tests/unit/transposition_table_test.cpp`.

Tasks:

1. Replace mutable-reference probe results with copied data plus slot identity.
2. Move overwrite/replacement writes into `TranspositionTable::store()`.
3. Keep the 10-byte layout, 16-bit key, generation bits, and replacement policy unchanged.
4. Update root search, minimax, and PV extraction to use the new API.
5. Expand tests for hit/miss, empty-slot choice, depth/age/exact/PV replacement, generation, clear,
   occupancy, and fullness.

Exit criteria: existing tests plus TT tests pass; single-thread timed smoke searches return legal
moves and baseline metrics are reported. No helpers exist yet.

### Phase 2 — Split shared and per-thread search state

Files: `search.hpp`, `search.cpp`, and a new `intsect-tests/unit/search_test.cpp` registered in
`intsect-tests/CMakeLists.txt`.

Tasks:

1. Introduce `SearchShared`, `ThreadSearchData`, and `SearchSession` as plain structs.
2. Move buffers, killers, root second-best, aspiration/PV state, board, and node count into worker
   slots. Any ordering tables added later (history, counter-move; see
   [SEARCH_ANALYSIS_MOVE_ORDERING_AND_PVS.md](SEARCH_ANALYSIS_MOVE_ORDERING_AND_PVS.md)) are also
   per-worker state. Both plans restructure `minimax()`, so agree on their order before starting.
3. Make stop an atomic flag even for one thread; keep deadline and final result main-only.
4. Advance TT generation once per search, outside the worker.
5. Preserve quiescence, null-move pruning, aspiration, mate-score conversion, killer ordering, and
   current clock-check locations.
6. Route all workers through one `run_worker()` function; `threads = 1` executes only slot 0.

Exit criteria: existing tests and new state/stop tests pass; one-thread release smoke results are
reported against Phase 0 without an exact-move assertion.

### Phase 3 — Add thread configuration and arenant arguments

Files: `intsect-cli/src/main.cpp`, `search.hpp/.cpp`, `intsect-engine/CMakeLists.txt`,
`intsect-arenant/src/arenant.cpp`,
`intsect-arenant/include/intsect_arenant/arenant.hpp`, `intsect-tests/unit/arenant_test.cpp`, normal
engines YAML examples, and `.github/workflows/ci.yml`.

Tasks:

1. Put `resolve_thread_count()` in `search.hpp/.cpp` so the existing test target can exercise pure
   resolution for omitted/all/half/quarter/N with injected CPU counts, including 0, 1, 2, odd counts,
   and 12.
2. Parse `--threads` in `intsect-cli/src/main.cpp` before arguments are joined into UHP commands;
   reject invalid values and log the resolved count once at startup.
3. Link `Threads::Threads` through the engine target.
4. Add quote-aware engine-entry parsing into the existing `EngineSpec.cmd` vector.
5. Test quoted paths, arguments, malformed quotes, relative paths and `latest`. Ignore `intsect <folder>` (it's functionality can be removed).
6. Use `--threads 3` for supported fresh Intsect entries in normal and generated CI YAML. Add a
   fresh-binary example to the normal configuration; leave unsupported older/external binaries
   unchanged.

Exit criteria: resolver/parser tests pass on Ubuntu and Windows; a release CLI logs the resolved
thread count; an arenant smoke match proves each entry receives its own arguments.

### Phase 4 — Spawn identical Lazy SMP helpers

Files: primarily `search.hpp/.cpp` and `search_test.cpp`.

Tasks:

1. Implement `run_spawned()` with `threads - 1` `std::thread`s plus the calling main worker.
2. Start all workers from equivalent root boards and identical depth schedules.
3. Share only the TT and stop flag; keep all other search state per worker.
4. Preserve main-only clock, results, PV/logging, legal fallback, and post-join TT scans.
5. Join every worker before returning. Keep `threads = 1` on a no-spawn path.
6. Audit engine evaluation/move generation for mutable globals before enabling helpers.

Exit criteria:

- Repeated 1/2/4-thread timed searches return legal moves and join cleanly.
- `newgame`/TT clear after a search cannot overlap active workers.
- Deadline overshoot and completed depths are recorded, not hidden by flaky exact-time assertions.
- Ubuntu and Windows test suites pass with `INTSECT_VALIDATE_BESTMOVE` enabled.
- ASan/UBSan runs remain useful where compatible. ThreadSanitizer is informative only: intentional
  TT races mean it is not a clean correctness gate for this owner-selected design.

This phase establishes correctness and the identical-helper performance baseline; it is not yet the
final strength candidate.

### Phase 5 — Add depth skipping and measure separately

Files: `search.hpp/.cpp`, search tests, and this document’s results section.

Tasks:

1. Add deterministic Stockfish-style helper depth skipping while leaving main at the normal full
   depth sequence.
2. Before choosing `skipSize`/`skipPhase` values, present the candidate schedules and baseline
   measurements to the owner; those parameter values are a later decision gate, not silently fixed
   by this plan.
3. Compare identical helpers vs depth skipping at 1/2/4/8 threads with one engine and no competing
   arenant games.
4. Measure NPS, completed-depth/time-to-depth, TT hits/cutoffs/fullness, deadline overshoot, thread
   spawn cost, and per-thread memory. Use release builds and repeated runs.
5. Keep root-move shuffling and evaluation offsets out of this comparison.
6. Before enabling depth skipping, audit `action_buffers` sizing: it is allocated as
   `MAX_SEARCH_DEPTH + MAX_Q_SEARCH_DEPTH` and indexed by `search_depth + q_search_depth`, while the
   qsearch cap grows with `search_depth`. Helpers that run ahead of main make deep indices more
   likely; size the buffers for the real maximum or bound the index.

Exit criteria: the owner receives a like-for-like baseline/depth-skip comparison and chooses the
strength candidate. A NPS increase alone is not declared a strength win.

### Phase 6 — Run acceptance and update documentation

Acceptance configuration:

- Same release binary on both sides, configured through quoted YAML arguments as `--threads 1` and
  `--threads 4`.
- `starting_positions.txt`, normal color swapping/repetitions, **400 completed games**, zero engine
  errors, **50 ms/move**.
- On the documented 10-core/12-thread laptop, use **arenant `--jobs 2`**, giving at most 8 searching
  threads.
- Conceptually:

  ```bash
  intsect-arenant \
    --engines-file engines/parallel-1v4.yaml \
    --positions-file starting_positions.txt \
    --results-path arenant_results.txt \
    --time-limit 0.05 \
    --max-games 400 \
    --jobs 2
  ```

- If errors occur, fix them and rerun; `--max-games` counts attempts, so require the final RESULTS
  block to show 400 completed games and zero errors.
- Report the raw RESULTS block, exact binary commit, YAML, time control, jobs, and machine details to
  the owner. The owner judges strength; no confidence interval, SPRT, or automatic merge gate is
  added.

Documentation tasks:

1. Update `intsect-cpp/README.md` with startup `--threads`, its all-minus-2 default, rounding,
   examples, core-budget warning, quoted YAML arguments, and release-build requirement. Also correct
   the stale CLI table entry that still describes `bestmove` as unimplemented.
2. Document that normal/CI fresh Intsect entries use 3 threads while the acceptance match uses 1/4.
3. Record Phase 0–6 measurements and the owner’s acceptance decision in this document.
4. Keep CI’s existing 25 ms/move report-only match distinct from the 50 ms acceptance match.

## 5. Test matrix

| Area | Required checks |
|---|---|
| TT unit | Existing single-thread behavior, copied probes, store/replacement policy, generation, clear, fullness |
| Thread resolver | Omitted/all/half/quarter/N, floor rounding, minimum 1, zero reported CPUs, invalid input |
| YAML parser | Quote-aware args, spaces in paths, malformed quotes, relative paths, `latest` |
| Search smoke | Timed 1/2/4-thread searches return legal moves; no fixed-depth or exact-best-move assertion |
| Lifecycle | All workers join; generation advances once; clear/fullness never overlap active workers |
| Deadline | Record overshoot at current check locations; derive any warning threshold from the 1-thread baseline |
| Stress | Repeated searches and game resets at several thread counts with best-move validation enabled |
| Platforms | Ubuntu and Windows build/test; release-built engines for every performance/strength run |
| Sanitizers | ASan/UBSan where compatible; TSan findings reviewed as expected consequences of the accepted TT race, not treated as a clean gate |

Time-based tests must avoid brittle assertions on exact depth, exact move, or hard real-time deadlines.
Correctness gates are legal actions, clean lifecycle, existing tests, and error-free stress runs;
performance results are reported separately.

## 6. Risks and mitigations

| Risk | Mitigation in v1 | Residual limitation |
|---|---|---|
| Intentional non-atomic TT races are C++ UB | Isolate in TT, copied probes, TT-owned store, stress tests, legal-move validation | Rare torn/collision corruption remains possible; TSan cannot certify correctness |
| Stale slot between probe and store | TT re-reads during store and owns replacement | Last-writer-wins can still discard newer work |
| False sharing from 32-byte clusters | Measure before changing layout | Remains in v1; 16-byte/64-byte repack would reduce capacity at fixed memory |
| Default all-minus-2 oversubscribes arenant | Explicit `--threads 3` in normal/CI YAML; explicit 1/4 and `--jobs 2` for acceptance | Unflagged interactive/arena callers can still oversubscribe |
| Identical helpers duplicate work | Establish baseline, then test depth skipping separately | Baseline may scale poorly; that is measurement input, not final acceptance |
| Thread spawn cost at 20–50 ms | Measure in Phase 5 | Persistent pool may become necessary |
| Per-thread buffers/boards increase memory | Preallocate slots and measure at high counts | Default all-minus-2 can use substantial memory |
| Stop delayed by current check locations | Main publishes stop; helpers poll at corresponding points and between iterations; join before return | Overshoot must be measured |
| Timed tests are flaky | No exact move/depth gate; repeat and report distributions | Less deterministic regression evidence than fixed-depth search |
| External engines do not support `--threads` | Per-entry quoted args; change only supported engines | Nokamute needs separate verification |
| Logging distorts short matches | Release builds and main-only logging | Debug/fast performance results are not comparable |

## 7. Extensions deliberately deferred

These are design options, not hidden v1 scope:

1. **Persistent worker pool**: replace `run_spawned()` with a condition-variable lifecycle while
   reusing `SearchSession` and `run_worker()`. Add generations, shutdown, and idle/wake handling.
2. **Validated atomic TT**: replace the accepted racy implementation behind the same probe/store
   boundary. Evaluate atomic words/key validation and a 16-byte, 4-per-64-byte layout; at fixed TT
   memory the latter has roughly two-thirds of the current entry capacity.
3. **More diversity**: after depth skipping, independently test seeded root-move shuffling and tiny
   per-thread evaluation offsets. Change one knob at a time.
4. **Combine helper results**: compare completed main/helper iterations before selecting a move.
   Requires rules for incomplete iterations, score comparability, synchronization, and deadlines.
5. **Clock amortization**: test main-thread clock reads every 1024 nodes or at fixed time intervals
   after the current-location baseline exists.
6. **Larger-machine parallelism**: revisit root splitting, ABDADA/work stealing, affinity, and NUMA
   only if measurements beyond 8–16 threads justify them.
7. **Automated strength inference**: SPRT or confidence-interval tooling can be added later if the
   owner wants automatic statistical judgments instead of reviewing raw arenant results.
8. **threads voting on the best move**: Let each thread vote on what it thinks is the best move based on score,
  depth, and distance from worst score (compared to other threads).

Once finished with the work, add some notes on how to implement 1, 3, 5 and 8.

## 8. Research context

The original recommendation remains Lazy SMP because it is simple and widely used in strong
shared-memory chess engines. Chess NPS/time-to-depth/Elo figures are directional only; they are not
acceptance targets for Intsect. Root splitting, YBWC, ABDADA, and DTS remain alternatives to revisit
only if measurements contradict the expected Lazy SMP trade-offs.

References retained from the research proposal:

- Chess Programming Wiki: Parallel Search, Lazy SMP, ABDADA, Shared Hash Table, Transposition Table —
  <https://chessprogramming.org/Parallel_Search>
- Stockfish wiki, “Useful data” —
  <https://official-stockfish.github.io/docs/stockfish-wiki/Useful-data.html>
- Stockfish source: `src/search.cpp`, `src/thread.cpp`, `src/tt.h`
- TalkChess discussions of Lazy SMP/YBWC/DTS and helper depth scheduling —
  <https://talkchess.com/>
- anematode, “Optimizing for non-uniform memory and cache effects in Stockfish” —
  <https://anemato.de/blog/nuca>

See also [PARALLEL_ARENANT_PLAN.md](PARALLEL_ARENANT_PLAN.md) for game-level parallelism. The two
forms compose multiplicatively: `arenant jobs × engine search threads` determines potential CPU
oversubscription.
