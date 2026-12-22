# Parallel Search — Research Conclusions & Design

Status: proposal (no code changed yet). Scope: `intsect-cpp/` engine only.

## TL;DR

- The state of the art for shared-memory game-tree search is **Lazy SMP**: every thread runs its
  own independent iterative-deepening search from the root, and the *only* thing they share is a
  lock-free transposition table. No work splitting, no young-siblings wait, no locks on the hot
  path. This matches your decision to skip Young Siblings Wait.
- Lazy SMP beats YBWC / ABDADA / DTS in practice (Stockfish, Berserk, Cheng, Andscacs, ... all
  converged on it), scales to 8+ threads with ~linear NPS growth, and is dramatically simpler to
  get correct. The measured cost is that time-to-depth scales worse than NPS (~2.4x at 8 threads
  vs ~7.2x NPS) — but Elo still goes up strongly (Stockfish 8t vs 1t ≈ +180 Elo at LTC), because
  the shared TT lets all threads benefit from each other's work.
- For this engine the change is very tractable: the search is already a clean recursive alpha-beta
  with a TT, mate scores are already stored ply-relative (so entries written by one thread are
  valid for another at a different depth), and `Board` is copyable. The main work is (a) making
  the TT safe for racy lock-free access, and (b) splitting the per-search state in
  `MinimaxSharedData` into per-thread vs shared parts.

## 1. The options on the table

| Approach | Idea | Verdict |
|---|---|---|
| **Young Siblings Wait (YBWC)** | Parallelize only after the first ("youngest brother") child is fully searched; siblings then run in parallel | **Excluded by you.** Historically important (old Stockfish), but complex and scales worse than Lazy SMP |
| **ABDADA** | Distributed YBWC/αβ* with speculative parallelism; lock-free shared hash with "right of the eldest" | Good on 32–64+ cores in some tests, but not used by top engines on shared memory; added complexity |
| **DTS (Dynamic Tree Splitting)** | Split the tree dynamically at nodes | Old Stockfish approach; abandoned for Lazy SMP |
| **Root splitting** | Each thread owns a subset of root moves, shares TT | Can be combined with Lazy SMP, but complicates best-move selection and aspiration; not needed at our thread counts |
| **Lazy SMP** | All threads search the same root independently; share only a lock-free TT; small per-thread perturbations for diversity | **Recommended.** SOTA in practice, simplest, best measured scaling per complexity |

Sources: Chess Programming Wiki (Parallel Search, Lazy SMP, ABDADA, Shared Hash Table), Stockfish
wiki "Useful data", TalkChess threads "Empirical results with Lazy SMP, YBWC, DTS" and
"What's the best Lazy SMP logic?".

### How Lazy SMP actually works (Stockfish-style)

1. **N threads each run full iterative deepening from the root** on their *own copy* of the
   board. There is no explicit work distribution.
2. **One shared, lock-free TT** is the only communication channel. Threads probe it for cutoffs
   and TT-moves, and store their results. Races are explicitly tolerated ("racy access"): a torn
   or stale entry is detected via the stored key and discarded, so worst case is lost work, never
   a wrong move.
3. **Diversity comes from small per-thread differences**, so threads don't all walk the identical
   tree: helper threads search with a depth offset / depth stride (Stockfish's `skipSize` /
   `skipPhase`: e.g. helper *i* skips depths according to `i`, effectively racing ahead to deeper
   iterations and pre-filling the TT), and/or a slightly shuffled root move order, and/or a tiny
   per-thread eval offset ("contempt"-like). This is what makes the shared TT pay off: helpers
   populate deep entries that the main thread then hits.
4. **Only the main thread owns the clock, the stop flag, and the output.** It runs normal time
   management, and when it decides to stop it sets an atomic stop flag; helpers poll it (cheap
   atomic load) and unwind. The best move is taken from the main thread's last *completed*
   iteration; helper results are discarded.
5. **Per-thread state stays per-thread**: killers, history heuristics, action buffers, aspiration
   windows, PV. Only the TT (and the stop flag) are shared.

### Measured expectations (chess, but directionally applicable)

- NPS scaling 1→8 threads ≈ **6.8–7.2x** for Lazy SMP engines (Stockfish YBWC measured 6.85x).
- Time-to-depth 1→8 threads ≈ **2.4x** — sublinear, this is the known weakness.
- Elo: Stockfish 8t vs 1t ≈ **+178 Elo** at 60+0.6; smaller engines +60…+190. Gains continue,
  diminishing, at 16–32+ threads.
- Hive has a high branching factor and lots of transpositions, so the shared TT should be worth
  at least as much here as in chess — arguably more.

## 2. What this means for our codebase

Current shape (`intsect-engine/src/search.cpp`, `include/intsect/search.hpp`):

- `get_best_action(Board&, float time_limit_s, TranspositionTable&)` →
  `timed_iterative_deepening` → `iterative_deepening` — single-threaded.
- `MinimaxSharedData` bundles **both** shared and per-thread state:
  - shared-worthy: `TT`, `deadline`
  - must become per-thread: `action_buffers` (indexed by `search_depth`!), `killers`,
    `root_second_best`, `times_up`
- `minimax()` is a recursive negamax-style alpha-beta: TT probe at entry, null-move pruning
  (R=3, non-PV, depth≥3), TT-move + root-second-best + killer ordering, aspiration windows at the
  root, store on exit via `res.entry.overwrite_if_better(...)`. Leaf = `evaluate_board`.
- TT (`transposition_table.hpp`): `std::vector<TTCluster>`, cluster = 3 × 10-byte `TTEntry` +
  2B padding = 32B. **Plain, non-atomic access**; `probe()` returns a `ProbeResult` holding a
  `TTEntry&` that the search later writes through. 5-bit generation for ageing.
- Mate scores are stored **ply-relative** (`mate_score_to_tt/from_tt` vs `search_depth`), so a TT
  entry written by a thread searching deeper is interpreted correctly by another thread. This is
  exactly what a shared TT needs — keep it.
- CLI (`intsect-cli/src/main.cpp`): one `EngineState` owns the board + a 512 MB TT;
  `cmd_bestmove` calls `get_best_action(board, time_limit_s, TT)`.

### Thread-safety audit — what must change

1. **TT must become safe for racy, lock-free access.** Today `probe()` hands out a reference and
   the search writes through it; with N threads that's torn writes all over. Proposal:
   - Repack the entry to **16 bytes** (pad the action to 4B + key 2B + score 2B + depth 1B +
     genBound/pv 1B + 6B spare) and use **4 entries per 64-byte cluster = exactly one cache
     line**, which also kills false sharing between adjacent 32B clusters.
   - Store each entry as **two `std::atomic<u64>`** words with the 16-bit key XOR-folded into
     both words (StratChess-style XOR validation): a probe accepts the entry only if the decoded
     key matches, so torn reads are detected and discarded. Relaxed memory ordering is enough.
     Alternative: Stockfish-style fully racy plain stores + key16 check on probe (accepted risk
     of a torn-but-key-matching entry). I recommend the XOR-validated atomics — it's cheap and
     removes the "wrong score for right key" failure mode.
   - Restructure `ProbeResult`: return a **cluster index + slot index** (or the expanded data
     plus a store method), not a mutable reference. Store becomes a separate atomic write; the
     `overwrite_if_better` decision can race benignly (two threads may both decide to write —
     last writer wins, both entries were valid).
   - `generation` is bumped once per move by the main thread only (`new_search()`), before helpers
     start; threads copy it into their local state at search start, so no atomic needed there.
2. **Split `MinimaxSharedData`** into:
   - `SearchShared` (shared across threads): `TranspositionTable&`, `std::atomic<bool> stop`,
     deadline, node counter (atomic, for reporting).
   - `ThreadSearchData` (per thread): `action_buffers` (100 × 400 × sizeof(Action) ≈ 320 KB per
     thread — fine), `killers`, `root_second_best`, aspiration state, `is_main` flag.
3. **Clock checks**: `minimax` currently calls `steady_clock::now()` **at every node**
   (`times_up(shared_data.deadline)`). Replace with a cheap `shared.stop.load(relaxed)` per node;
   only the main thread refreshes the flag from the clock, and only every ~1024–4096 nodes (amortize
   the syscall). This is a pure win even single-threaded.
4. **Board**: give each thread its own `Board` copy of the root (the code already passes `Board`
   by value in `principal_variation_from_tt`, so copies are supported). `evaluate_board` mutates
   pin caches on the board — fine, each thread has its own.
5. **Logging / PV printing / board visualization**: gate to the main thread (`is_main`), or keep
   spdlog (thread-safe) but expect interleaved lines from helpers — better to silence helpers
   below INFO.
6. **Verify no mutable globals** in `evaluate.cpp` / `move_generation.hpp` (pin caches live on
   `Board`, good). Quick audit needed before spawning threads.
7. **Stop semantics**: keep the current "only fully completed iterations update the best move"
   rule on the main thread; helpers just unwind on `stop`. `get_best_action`'s legality check
   stays on the main thread.

## 3. Proposed design

### API

```cpp
struct SearchParams {
    unsigned threads = 1;          // 1 = current behavior, bit-for-bit
    int max_depth = MAX_SEARCH_DEPTH; // optional fixed-depth mode (benchmarks/tests)
};

// New entry point; keeps the old one as a thin wrapper with threads = 1
Action get_best_action(Board& board, float time_limit_s,
                       TranspositionTable& TT, SearchParams params = {});
```

Internally a small `Searcher`/`ThreadPool`:

- One persistent pool of `threads - 1` helper `std::thread`s + the calling (main) thread,
  synchronized with a `std::mutex` + `std::condition_variable` and a generation counter per
  `go` (avoids thread-spawn cost per move; spawn-per-search would also be fine at our time
  controls, but a pool is cleaner for UHP where `bestmove` is called every move).
- On `go`: main thread does `TT.new_search()`, copies the root board to each worker's slot,
  sets `stop = false`, releases workers.
- **Main thread (idx 0)**: runs `iterative_deepening` exactly as today, plus clock→`stop`
  refresh every 1024 nodes and helper depth = full sequence 1,2,3,…
- **Helper thread idx i**: runs the same `iterative_deepening` but with a depth stride/offset
  for diversity, e.g. Stockfish-like: search depths `d` where `d % skipSize != skipPhase(i)`
  (skipSize ~6), or simpler: helper searches depths `1, 2, …` but starts its root loop at
  `d0 = 1 + (i % 3)` and increments by `1 + (i % 2)`; optional small root-move shuffle seeded
  by `i`. Tune empirically.
- Helpers never touch the clock, never log, never print PVs; they only poll `stop`.
- When the main thread finishes (time up or max depth), it sets `stop = true`, wakes/joins
  helpers, then returns its own last completed iteration's best action (current logic already
  does this via `times_up`/`exact_result`).

### CLI integration (UHP)

UHP has no `setoption`, so: accept `bestmove ... threads N` / `go ... threads N` (the parser
already handles `go time <ms>`; add `threads <n>`), defaulting to an env var
`INTSECT_THREADS` or `std::thread::hardware_concurrency()` capped at something sane (e.g. 8).
`EngineState` holds the `SearchParams`; the TT stays a single shared 512 MB table — do **not**
partition it per thread in Lazy SMP.

### TT sizing / NUMA

- Keep one shared TT (that's the point of Lazy SMP). 512 MB shared by all threads is fine.
- On big machines (>16 threads) consider thread pinning (`pthread_setaffinity` /
  `SetThreadAffinityMask`) and NUCA-aware TT (see anematode's "Optimizing for non-uniform memory
  and cache effects in Stockfish") — defer until we measure on >8 cores.

## 4. Diversity knobs (the "lazy" magic) — pick empirically

1. Helper depth stride/offset (Stockfish `skipSize`/`skipPhase`) — **primary knob**.
2. Per-helper root move shuffle (seeded by thread idx) — cheap, effective.
3. Tiny per-thread eval offset (±few cp) — helps break ties differently; optional.

Measure NPS, time-to-depth, and self-play Elo for each; keep what wins. Start with (1) only.

## 5. Testing & measurement plan

- **Regression**: `threads = 1` must reproduce current behavior exactly (same best move at fixed
  depth on a set of positions from `starting_positions.txt` / `intsect-data/regressions/`).
- **Correctness under threads**: multithreaded fixed-depth search returns a legal move
  (`INTSECT_VALIDATE_BESTMOVE` path already exists in the CLI), respects the time limit
  (wall-clock assertion), and `ctest --preset debug` stays green (perft unaffected — search only).
- **Not a correctness requirement**: identical best move across thread counts — racy TT means
  different (usually equal-or-better) moves; assert legality + score sanity instead.
- **Performance**: NPS vs thread count (1,2,4,8), time-to-depth vs threads, then self-play with
  the repo's arena tooling (arenant, `engines/`) 1t vs 4t/8t at a fixed time control.
- Watch TT fullness and the fraction of cutoffs from TT hits (already logged) — should rise
  with threads.

## 6. Alternatives — when to revisit

- **Root splitting hybrid** (partition root moves across threads): if we ever need >16 threads
  and time-to-depth becomes the bottleneck, this combines well with Lazy SMP.
- **ABDADA / work-stealing**: only if measurements show Lazy SMP saturating early on many cores
  (some 32–64 core reports favor ABDADA there).
- **Per-NUMA TT shards**: only on multi-socket machines (NUCA).

## 7. Implementation checklist (file by file)

- `transposition_table.hpp`: 16-byte entries (two `std::atomic<u64>`, XOR-validated), 4 per
  64B cluster, `probe` returns slot (index + expanded data), `store(slot, TTData)` atomic
  write, keep `overwrite_if_better` replacement policy, keep generation scheme.
- `search.hpp` / `search.cpp`: split `MinimaxSharedData` → `SearchShared` (TT, atomic stop,
  atomic node counter) + per-thread `ThreadSearchData` (buffers, killers, root_second_best);
  replace per-node clock call with `stop.load(relaxed)`, main-thread clock refresh every 1024
  nodes; add `SearchParams` + `Searcher` pool; helper depth stride; `get_best_action` overload.
- `intsect-cli/src/main.cpp`: parse `threads N` on `go`/`bestmove`, env-var default, pass
  `SearchParams` through `EngineState`.
- `intsect-tests/`: add search tests (legal move under threads, time respected, threads=1
  determinism vs recorded best moves).
- Docs: update `intsect-cpp/README.md` CLI section with `threads`.

## Sources

- Chess Programming Wiki: Parallel Search, Lazy SMP, ABDADA, Shared Hash Table, Transposition
  Table — https://chessprogramming.org/Parallel_Search , /Lazy_SMP , /ABDADA , /Shared_Hash_Table
- Stockfish wiki "Useful data" (thread scaling, Elo) — official-stockfish.github.io/docs/stockfish-wiki/Useful-data.html
- Stockfish source `src/search.cpp`, `src/thread.cpp`, `src/tt.h` (skipSize/skipPhase, racy TT, stop flag)
- TalkChess: "Empirical results with Lazy SMP, YBWC, DTS" (t=56019), "What's the best Lazy SMP
  logic?" (t=69507), "Lazy SMP and 44 cores" — talkchess.com
- anematode, "Optimizing for non-uniform memory and cache effects in Stockfish" (NUCA) — anemato.de/blog/nuca
- StratChess PR #748 "Lock-free transposition table: XOR-validated atomic entries" (two-u64
  XOR-checksum entries) — github.com/theEscape2207/StratChess

See also: [PARALLEL_ARENANT_PLAN.md](PARALLEL_ARENANT_PLAN.md) for parallelizing the arenant
(running many games in parallel across cores) — note the core budget is `arenant --jobs ×
engine threads`.
