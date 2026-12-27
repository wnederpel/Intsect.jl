# Search Analysis: Move Ordering Instrumentation & PVS/NegaScout Gap Analysis

> Date: 2026-12-27
> Author: Vibe (async engineering agent)
> Status: TT fixes applied. Remaining items are algorithmic improvements pending implementation.

---

## Table of Contents

1. [Move Ordering Instrumentation Results](#1-move-ordering-instrumentation-results)
2. [PVS/NegaScout Gap Analysis](#2-pvsnegascout-gap-analysis)
3. [Transposition Table Analysis](#3-transposition-table-analysis)
4. [Recommendations](#4-recommendations)
5. [Appendix: Instrumentation Code](#appendix-instrumentation-code)

---

## 1. Move Ordering Instrumentation Results

### Methodology

Instrumentation was added to `intsect-engine/src/search.cpp` via a `SearchStats` struct that tracks:

- **Beta cutoff index histogram**: When a beta cutoff occurs, which move index (0-based) in the ordered move list caused it
- **TT hit rate**: Proportion of TT probes that found a matching entry
- **Null move effectiveness**: Proportion of null-move attempts that caused a cutoff
- **Total nodes searched** and **total beta cutoffs**

The instrumented binary was run on positions from `starting_positions.txt` (1000 ten-ply UHP positions) at various time limits (1s, 2s, 5s, 10s).

### Results Summary

Aggregated across 5 positions at 1s/move:

| Metric | Range | Interpretation |
|--------|-------|----------------|
| **Cutoffs at index 0** (first move tried) | **73–85%** | TT move or killer immediately causes cutoff |
| **Cutoffs at index 1** | 8–15% | Second move tried causes cutoff |
| **Cutoffs at index 2+** | ~5–15% | Ordering failed, had to search deeper into the move list |
| **Average cutoff index** | **0.80–1.12** | Lower is better; 0.0 = perfect ordering |
| **TT hit rate** | 15–29% | How often TT provides useful information |
| **Null move cutoff rate** | 17–60% | When attempted, how often null-move prunes the subtree |

### Detailed Per-Position Data (1s/move)

```
Position 1: 84.5% idx0,  7.8% idx1,  2.0% idx2,  avg=0.80, TT=17.8%, null=44.7%
Position 2: 78.8% idx0, 10.9% idx1,  3.0% idx2,  avg=1.09, TT=29.2%, null=17.4%
Position 3: 73.5% idx0, 15.5% idx1,  5.6% idx2,  avg=0.89, TT=20.8%, null=59.7%
Position 4: 77.0% idx0, 12.6% idx1,  3.3% idx2,  avg=0.95, TT=18.9%, null=44.4%
Position 5: 77.8% idx0, 11.5% idx1,  2.9% idx2,  avg=1.12, TT=19.0%, null=33.4%
```

Deeper search (10s, reaching depth 8):

```
83.1% idx0, 7.9% idx1, 2.1% idx2, 1.0% idx3, avg=0.86, TT=15.4%, null=46.2%
Total nodes: 3,558,532 | Total cutoffs: 1,887,792
```

### Analysis

**The move ordering is already quite good.** ~80% first-move cutoff rate is solid for a engine without history heuristic or PVS. The TT move + killer combination is usually sufficient to cause an immediate cutoff.

**Key observations:**

1. **Ordering quality is stable across depths** — the ~80% first-move cutoff rate holds from depth 1 through depth 8, suggesting the TT/killer approach scales well.

2. **15–27% of cutoffs happen at index 1+** — these represent wasted work where the first move tried didn't cause a cutoff. PVS null-window search would help most here (see below).

3. **TT hit rate of ~18% is moderate** — a larger TT or better replacement scheme could improve this. The current TT uses 3-entry clusters with a custom replacement policy.

4. **Null move pruning is effective** — 17–60% cutoff rate when attempted. The wide variance suggests position-dependent effectiveness (more effective in open positions, less in closed ones).

5. **Long tail exists** — cutoffs at indices 5–24+ show some nodes search many moves before cutting off. This is where LMR and better ordering would help most.

### Current Move Ordering Pipeline

The search reorders moves in this priority order:

1. **TT move** (if legal in current position)
2. **Root second-best** (at root only, from previous iteration)
3. **Killers** (at non-PV nodes, 4 per ply)
4. **Everything else** in generation order (moves of placed pieces first, then placements)

The baseline generation order is purely structural — no heuristic value is applied beyond TT/killers.

---

## 2. PVS/NegaScout Gap Analysis

The current implementation (`intsect-engine/src/search.cpp`) is **plain alpha-beta** with the following features already present:

- ✅ Transposition table (with EXACT/LOWER_BOUND/UPPER_BOUND flag types)
- ✅ Killer move table (4 slots per ply)
- ✅ Null-move pruning (R=3, non-PV nodes at depth ≥ 3)
- ✅ Aspiration windows (in iterative deepening)
- ✅ Quiescence search (noisy moves only, stand-pat, depth-capped)
- ✅ Iterative deepening
- ✅ Mate score ply-adjustment for TT storage
- ✅ Root second-best move ordering

The following PVS/NegaScout concepts are **missing**, ordered by expected impact:

### 2.1 PVS Null-Window Search (HIGHEST IMPACT — completely absent)

> **Clarification: Null-window vs Aspiration windows**
>
> These are frequently confused but are different techniques:
>
> | Technique | Present? | Location |
> |-----------|----------|----------|
> | **Aspiration windows** | ✅ Yes | Root only, in `iterative_deepening()` — narrows `(score-δ, score+δ)` around the expected score from the previous iteration |
> | **Null-move's null window** | ✅ Yes | One specific use in null-move pruning: `null_data.beta = -1 * (d.beta - 1)` |
> | **PVS null-window for regular moves** | ❌ **No** | Not in the move loop — every move gets the full `(alpha, beta)` window |
>
> The move loop currently does this for **every** move:
> ```cpp
> MinimaxData new_data = d;
> new_data.alpha = -1 * d.beta;   // full window
> new_data.beta = -1 * d.alpha;   // full window
> ```

**Current behavior:** Every move is searched with the full `(alpha, beta)` window.

**PVS behavior:**
```
Search first move with full window (alpha, beta)
For all remaining moves:
    Search with null window (alpha, alpha + 1)    // "can this beat alpha?"
    If score > alpha (failed high):
        Re-search with full window (alpha, beta)  // it might be the new best
    Else:
        Move is proven worse — no re-search needed
```

**Why it matters:** In a well-ordered tree, ~90%+ of non-first moves get disproven by the null-window search alone. The instrumentation shows 15–27% of cutoffs happen at index 1+, meaning the first move often fails to cutoff and subsequent moves are searched with full windows unnecessarily. PVS would eliminate most of this re-searching.

**Effort:** Moderate. Need to add a null-window flag to `MinimaxData` and handle re-search logic in the move loop.

**References:**
- [ChessProgramming: Principal Variation Search](https://www.chessprogramming.org/Principal_Variation_Search)
- [ChessProgramming: NegaScout](https://www.chessprogramming.org/NegaScout)

### 2.2 Late Move Reductions (LMR)

**Concept:** At non-PV nodes, for moves ordered late (index > 3 or so), search at reduced depth (e.g., `depth - 1`). If the reduced search fails high, re-search at full depth.

**Why it matters:** Exploits the observation that late moves are unlikely to be best. The instrumentation shows a long tail of cutoffs at indices 5+, meaning many late moves are searched at full depth when they could be searched shallower first.

**Effort:** Low. A few lines in the move loop with a reduction condition.

**References:**
- [ChessProgramming: Late Move Reductions](https://www.chessprogramming.org/Late_Move_Reductions)

### 2.3 History Heuristic

**Concept:** A table indexed by `(color, from_loc, to_loc)` that accumulates scores whenever a move causes a beta cutoff. Used to sort moves alongside killers.

**Why it matters:** Killers only track 4 moves per ply. History tracks *all* moves that have historically been good, providing better ordering for positions where killers haven't been populated yet. Could push more cutoffs from index 1+ to index 0.

**Effort:** Low. Add a table + update on cutoff + use in move prioritization.

**References:**
- [ChessProgramming: History Heuristic](https://www.chessprogramming.org/History_Heuristic)

### 2.4 Counter-Move Heuristic

**Concept:** Track `counter_move[opponent's last move]` = the move that proved best in response. When the opponent plays move X, try the counter-move early.

**Why it matters:** Especially effective in games with strong move dependencies. In Hive, placement positions and piece interactions create strong dependencies between consecutive moves.

**Effort:** Low. One table lookup + store on cutoff.

**Stockfish comparison:** Stockfish has three levels of this concept:
1. **Counter-move table** — single best response to each opponent move (same as described here)
2. **Counter-move history** — history scores for ALL responses to each opponent move (not just the best)
3. **Continuation history** — history indexed by the previous 1–6 moves (generalization to move sequences)

Stockfish does NOT use killers from nearby plies — it uses continuation history instead for cross-ply patterns.

**References:**
- [ChessProgramming: Countermove Heuristic](https://www.chessprogramming.org/Countermove_Heuristic)

### 2.5 Internal Iterative Deepening (IID)

**Concept:** At PV nodes where the TT has no move for the current position, do a shallow search (depth - 2) first just to get a good move to try first, then do the full search.

**Why it matters:** Helps when TT misses at PV nodes (which happens ~82% of the time based on the 18% TT hit rate). Provides a good first move even without TT guidance.

**Effort:** Moderate. Need to detect "PV node without TT move" and spawn a sub-search.

**References:**
- [ChessProgramming: Internal Iterative Deepening](https://www.chessprogramming.org/Internal_Iterative_Deepening)

### 2.6 Futility Pruning / Razoring

**Concept:**
- **Futility pruning:** At shallow depths (depth ≤ 2), if `static_eval + margin < alpha`, skip quiet moves entirely.
- **Razoring:** At very shallow depths, if `static_eval + margin < alpha`, drop directly to qsearch without searching any moves.

**Why it matters:** Complements null-move pruning. Null-move works at depth ≥ 3; futility/razoring work at depth ≤ 2, covering the shallow end.

**Effort:** Low. A few conditions before the move loop.

**References:**
- [ChessProgramming: Futility Pruning](https://www.chessprogramming.org/Futility_Pruning)
- [ChessProgramming: Razoring](https://www.chessprogramming.org/Razoring)

### 2.7 Singular Extensions

**Concept:** When one move at a node is significantly better than all alternatives (verified by a reduced-depth search of the alternatives), extend the search depth for that move.

**Why it matters:** Helps resolve critical positions where one move is clearly best. Lower priority — adds complexity and can be tricky to tune.

**Effort:** High. Requires additional searches at each node.

**References:**
- [ChessProgramming: Singular Extensions](https://www.chessprogramming.org/Singular_Extensions)

### 2.8 Killer Moves from Nearby Plies (ply − 2)

**Concept:** When ordering moves at ply N, also try killer moves stored at ply N−2 (same side to move). The legacy Julia implementation had this; it was lost in the C++ port.

**Current C++ code** (current ply only):
```cpp
if (!d.is_pv && d.search_depth < shared_data.killers.moves.size()) {
    for (Action killer : shared_data.killers.moves[d.search_depth]) {
        prioritize_action(killer);
    }
}
```

**Legacy Julia code** (current ply + same-side ply):
```julia
same_side_ply = max(1, ply - 2)
elseif is_killer(killer_table, ply, action_as_index) ||
       is_killer(killer_table, same_side_ply, action_as_index)
```

**Rationale:** The same player makes decisions at ply N and N−2. Similar board structures recur at the same game phase. Trying killers from N−2 is a cheap approximation of counter-move/continuation history.

**Does Stockfish use this?** No. Stockfish uses standard killers (current ply only) and relies on **continuation history** for cross-ply patterns instead. Continuation history is a more sophisticated approach — history tables indexed by the previous 1–6 moves, providing statistical ordering information across plies.

**Measured impact (implemented as experiment):** Tested on 5 starting positions at 2s/move, with instrumentation:

| Position | Nodes (with) | Nodes (without) | Δ nodes | Avg cutoff idx (with) | Avg cutoff idx (without) |
|----------|-------------|-----------------|---------|----------------------|--------------------------|
| 1 | 772,267 | 792,393 | −2.5% | 0.711 | 0.803 |
| 2 | 580,598 | 606,930 | −4.3% | 0.841 | 0.983 |
| 3 | 548,953 | 558,517 | −1.7% | 0.859 | 0.949 |
| 4 | 590,930 | 591,371 | −0.1% | 0.871 | 0.950 |
| 5 | 821,666 | 826,679 | −0.6% | 0.726 | 0.866 |

**Result:** Consistent improvement — fewer nodes and lower average cutoff index across all positions. Currently enabled in the code with a TODO note to revisit (keep, replace with continuation history, or revert based on arenant strength testing).

**Effort:** Very low. Port the Julia `same_side_ply` logic back to C++.

---

## 3. Transposition Table Analysis

### TT Fullness: Not a Problem

Measured fullness after a 2-second search: **11.8 permille (1.18% full)**.

The TT is 512MB with ~16.7M clusters × 3 entries = ~50M entry capacity. A typical search uses barely 1% of this. **Increasing TT size would provide zero benefit** — capacity is not the bottleneck.

### ~~Issue A: Replacement Scheme Bug~~ — FIXED

The `overwrite_if_better` function used `|` (bitwise OR) instead of `||` (logical OR), causing `relative_age()` to be treated as a truthy int — any entry from a previous generation was unconditionally overwritten. **Fixed** with a score-based replacement scheme that prefers EXACT bound > deeper depth > PV nodes > newer entries, with an aging penalty for stale entries.

### ~~Issue B: No Bound-Type Preference~~ — FIXED

Addressed as part of the Issue A fix — the new scoring scheme weights EXACT entries at 1000 points vs 0 for bound entries.

### ~~Issue C: Hash — 24 Unused Middle Bits~~ — REVERTED (unnecessary)

Initially XOR-folded all 64 hash bits into the 16-bit key via `tt_key_from_hash()`. **Reverted** — if the zobrist hash is uniformly random (which `splitmix64` provides), taking the top 16 bits vs XOR-folding all 64 bits produces equally random keys with identical collision probability. XOR-folding only helps when bit positions are biased, which they aren't with a good hash.

### Hashing Quality: Generally Fine

The zobrist hashing uses `split_mix64` with deterministic seeds. `split_mix64` has good avalanche properties. The incremental XOR updates during `do_action`/`undo` are correct. No changes needed here.

---

## 4. Recommendations

### Completed

- ✅ **TT replacement scheme fix** — score-based replacement (EXACT > depth > PV > recency). Fixes the `|` vs `||` bug where `relative_age()` as truthy int caused unconditional overwrites.

### Reverted

- ❌ **TT hash key XOR-folding** — unnecessary when the hash is uniformly random. Top 16 bits are sufficient.

### Remaining Work (Priority Order)

1. **PVS null-window search** — Highest algorithmic impact, directly addresses the 15–27% of cutoffs at index 1+. The single biggest search improvement available. **Effort: Moderate.**

2. **History heuristic** — Low effort, pushes more cutoffs to index 0 by providing better ordering beyond just TT + killers. **Effort: Low.**

3. **Late Move Reductions (LMR)** — Low effort, addresses the long tail of late-move cutoffs visible in the instrumentation. **Effort: Low.**

4. **Counter-move heuristic** — Low effort, potentially effective given Hive's strong move dependencies. **Effort: Low.**

5. **Futility pruning / Razoring** — Low effort, covers the shallow-depth range where null-move doesn't apply. **Effort: Low.**

6. **Internal Iterative Deepening (IID)** — Moderate effort, helps at PV nodes without TT coverage. **Effort: Moderate.**

7. **Singular extensions** — High effort, lower priority. Consider only after the above are implemented and measured. **Effort: High.**

### Suggested Implementation Sequence

```
Step 1: PVS null-window search          (biggest algorithmic win, moderate effort)
Step 2: Measure with instrumented build (validate improvement)
Step 3: History heuristic               (quick win, low effort)
Step 4: LMR                             (addresses long tail)
Step 5: Counter-move heuristic          (Hive-specific benefit)
Step 6: Measure again, then consider IID/futility
```

### Measurement Approach

The instrumentation code (see appendix) can be reused to measure the impact of each change:

- **Primary metric:** Average cutoff index (lower = better)
- **Secondary metric:** % cutoffs at index 0 (higher = better)
- **Tertiary metric:** Total nodes searched at fixed depth (lower = better)
- **Validation:** Run arenant matches before/after each change

---

## Appendix: Instrumentation Code

The instrumentation added to `search.cpp` consists of:

### SearchStats Struct

```cpp
struct SearchStats {
    std::array<u64, 64> cutoff_histogram{};  // cutoff_histogram[i] = cutoffs at move index i
    u64 total_cutoffs = 0;
    u64 total_nodes = 0;
    u64 tt_hits = 0;
    u64 tt_probes = 0;
    u64 null_move_attempts = 0;
    u64 null_move_cutoffs = 0;
    std::array<u64, MAX_SEARCH_DEPTH> nodes_at_depth{};

    void record_cutoff(usize move_index) {
        total_cutoffs++;
        if (move_index < cutoff_histogram.size()) {
            cutoff_histogram[move_index]++;
        }
    }

    void print() const { /* prints histogram, averages, TT rate, null-move rate */ }
};
```

### Instrumentation Points in `minimax()`

1. **Node counting** (at function entry):
   ```cpp
   shared_data.stats.total_nodes++;
   if (d.search_depth < shared_data.stats.nodes_at_depth.size()) {
       shared_data.stats.nodes_at_depth[d.search_depth]++;
   }
   ```

2. **TT probe tracking** (before and after `TT.probe()`):
   ```cpp
   shared_data.stats.tt_probes++;
   ProbeResult res = shared_data.TT.probe(curr_hash);
   if (res.hit) { shared_data.stats.tt_hits++; ... }
   ```

3. **Null move tracking** (around null-move search):
   ```cpp
   shared_data.stats.null_move_attempts++;
   // ... null move search ...
   if (value >= d.beta) { shared_data.stats.null_move_cutoffs++; ... }
   ```

4. **Beta cutoff index** (in the move loop, at cutoff):
   ```cpp
   if (d.beta <= d.alpha) {
       shared_data.stats.record_cutoff(action_i);
       ...
   }
   ```

5. **Stats printing** (at end of `iterative_deepening()`):
   ```cpp
   shared_data.stats.print();
   ```

### Building the Instrumented Binary

```bash
cd intsect-cpp
cmake -B build/instrumented -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_CXX_COMPILER=g++ \
    -DCMAKE_CXX_FLAGS="-Wno-error=parentheses" \
    -DINTSECT_BUILD_TESTS=OFF
cmake --build build/instrumented --target intsect-cli -j8
```

> Note: The `-Wno-error=parentheses` flag is needed because the codebase uses `|` instead of `||` in some boolean expressions (a clang-ism that g++ flags as an error with `-Werror`).

### Running Instrumented Searches

```bash
# Single position
POSITION=$(head -1 starting_positions.txt)
echo "newgame Base+MLP;InProgress;white[1];${POSITION},bestmove 2,quit" | \
    ./intsect-cpp/build/instrumented/intsect-cli/intsect-cli 2>&1 | \
    grep -A 30 "Move Ordering Statistics"

# Multiple positions
for i in 1 2 3 4 5; do
    POSITION=$(sed -n "${i}p" starting_positions.txt)
    echo "newgame Base+MLP;InProgress;white[1];${POSITION},bestmove 1,quit" | \
        ./intsect-cpp/build/instrumented/intsect-cli/intsect-cli 2>&1 | \
        grep -E "Total nodes|Total beta|TT hit|Null move|Average cutoff|\[0\]:|\[1\]:"
    done
```
