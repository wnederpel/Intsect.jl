# Quiescence search — investigation report & implementation status

> The C++ engine in `intsect-cpp/` is the authoritative, actively developed code; the Julia
> code at the repo root is legacy reference (see root `AGENTS.md`). This report targets the
> C++ engine. Experiments were run twice: in Julia (fast iteration) and verified against the
> actual C++ sources compiled into a standalone experiment binary. All C++ numbers below are
> in `Value` units (i16 centipawn-like; `evaluate_board` returns `lround(score*100)`, so
> Julia float units × 100).

Date: 2026-04. Data: 250 positions from `starting_positions.txt` (ply ~10) + 1,200-game
sample (51,539 positions with real outcomes) of `intsect-cpp/intsect-data/positions/dataset.csv`.

## Current implementation status

The experiments and baseline below are historical. The live C++ engine now implements several of
the ideas, but not the exact original proposal:

| Idea | Status | Current implementation |
|---|---|---|
| 1. Noisy-move quiescence | **Mostly implemented** | Stand-pat, alpha/beta, recursive noisy moves, TT probes, and TT/killer ordering are present. Bottom-path depth-0 results are stored; deeper qsearch results are not. The cap is depth-dependent and starts at 1, not 8–12. |
| 2. Deepen when eval is unstable | **Not implemented, intentionally** | No instability-based deepening exists, matching the original recommendation to skip it. |
| 3. Smooth eval cliffs | **Implemented differently** | The pillbug bonus is danger-gated and the covered-queen penalty is capped at three free spots rather than smoothed quadratically. |
| 4. Queen race / tempo | **Implemented** | Free-spot value has a ply ramp, and a late-game fillers difference is included. Fillers approximate mobility with adjacent non-pinned ground-level pieces. |
| 5. Delta pruning | **Not implemented** | There are no category gain bounds or delta margins; the aspiration-window `delta` is unrelated. |
| 6. Immediate-surround moves | **Mostly implemented** | The general noisy filters include last-spot surrounds, but there is no dedicated qsearch extension budget. |

### Current TT storage rule

At the bottom of `minimax`, `should_store_tt_result` stores normal search results and initial
qsearch results (`q_search_depth == 0`) when they reach that store. Initial qsearch entries use TT
depth 0 and can subsequently be probed for cutoffs and move ordering. Qsearch depth 1 and higher is
not stored. Bottom-path depth-0 entries can contain `PASS` when no noisy move improves the result;
those entries remain available for score reuse, TT move ordering ignores `PASS`, and PV extraction
stops quietly instead of reporting an illegal action.

Game-over and stand-pat beta-cutoff early returns bypass that bottom store and remain unstored by
owner decision: they do not provide a useful TT move, and saving those static evaluations offers
little computation benefit. Interrupted searches are also never stored.

### Remaining gaps

- Tests now cover the depth-0 TT round-trip and storage policy, but there are no direct qsearch
  behavior tests or targeted evaluation-term tests; the noisy move-generation filters have
  extensive tests.
- `action_buffers` is sized using the constant `MAX_Q_SEARCH_DEPTH`, but its index includes a
  qsearch cap that grows with `search_depth`. Audit this pairing before very deep searches.

## Historical baseline at time of investigation

- **The baseline had no quiescence search.** `minimax` in `intsect-engine/src/search.cpp:199`:
  `if (d.depth_to_go <= 0 || board.gameover) return evaluate_board(board, d.search_depth);`
  — leaves are raw static eval, horizon effect unhandled.
- Eval (`intsect-engine/src/evaluate.cpp`) is the same shape as the Julia one: queen safety
  (free spots +2 each, enemy neighbor −3, enemy climber −10, covered queen −5×free, own
  pillbug/mosquito neighbor +20 cliff), ×`queen_safety_factor` (1→3 with ply), plus
  top-of-hive, piece freedom ×0.2, pieces-in-hand penalties; sign flipped for black to move.
- Search already has: TT with bounds/generation (`transposition_table.hpp`, probe at
  search.cpp:204, store via `overwrite_if_better` at :347), killer table (4/ply,
  `KILLERS_PER_PLY` in `search.hpp:10`), TT-move + root-second-best + killer move ordering
  (search.cpp:283–306), null-move pruning R=3 at non-PV depth≥3 (:234–252), aspiration
  windows (start_spread 400), ply-adjusted mate scores (`CHECK_MATE - search_depth`,
  `mate_score_to_tt/from_tt`). `MAX_SEARCH_DEPTH = 100`, `VALID_BUFFER_SIZE = 400`.
- No eval cache in C++ (unlike Julia's `eval_store`) — every leaf eval recomputes
  `update_ispinned_general` etc. (move/pinned stores are still cached on the board), so each
  leaf is relatively expensive; qsearch must be pruned.
- C++ noise measurement (250 positions, 15,005 moves, verified binary):
  |eval swing| per move: **mean 301, median 177, p90 630, p99 2038, max 5893**;
  static − 1-ply value: mean **−1340** (side to move gains ~13.4 float-units in one move on
  average); sign flips (|eval|>100): **108/250 = 43 %** — horizon effect confirmed in the
  C++ engine itself. (Julia cross-check: mean 2.9 / p99 20.3 / max 44.6, sign flips 36 %.)

## Historical findings per idea

### Idea 1 — noisy-move quiescence: STRONGLY SUPPORTED (unchanged, units ×100)
- The 43 % sign-flip rate and p99 swing of ~2000 mean stopping at a leaf is unreliable.
- Noisy classes behave as expected but the p99 swings occur in quiet-looking moves too.
  Measured per-category gains for the mover (Julia units → Value units):
  - beetle covering the **enemy queen**: +11…+32 → **+1100…+3200** (verified directly)
  - **placements adjacent to own queen** (+20 pillbug/mosquito cliff): p99 +20.4 → **+2000**
  - pinning a valuable enemy piece (ant/mosquito/queen/beetle): p99 +16.4 → **+1600**
  - unblocking a surrounded queen: up to +25 → **+2500**
  - overall max single-move swing: 44.6–58.9 → **~+4500…+5900**
- **TT / alpha-beta / killers in qsearch: yes.** Make qsearch an ordinary negamax over only
  noisy moves + stand-pat, reusing `MinimaxSharedData` (same TT, same killer table, same
  action buffers). In C++ the TT probe already happens before any early return if you place
  the qsearch call at the leaf branch — probe `TT` there (EXACT hit with `depth >= 0` can
  return immediately), store qsearch results as depth-0 entries. Keep the root no-cutoff
  rule (`search_depth == 0`). Cap qsearch plies (8–12) — answers the "never quiets down"
  downside.

### Idea 2 — deepen when eval unstable vs 1-ply: NOT SUPPORTED, skip (unchanged)
- cor(|static − v1|, |v1 − v3|) = 0.079 (Julia, 120 positions); mean |v1−v3| = 5.6,
  sign flips v1→v3 only 7 %. 1-ply instability does not predict deeper instability.

### Idea 3 — noisy eval terms: queen-safety cliffs dominate (unchanged, units ×100)
- Component swing per move (Julia units): queen safety mean 2.33 / p99 18 / max 43
  (→ ×100), freedom 1.26, hand 0.18, top-of-hive 0.04 (max 10 → 1000).
- The cliffs: enemy climber next to queen −10, covered queen −5×free, own
  pillbug/mosquito +20. Smooth the covered-queen penalty (e.g. −c·free²) and gate the +20
  bonus on actual danger (free ≤ 2) — do this *after* qsearch exists; the cliffs are what
  qsearch resolves, and removing them makes qsearch cheaper.

### Idea 4 — queen race / tempo: SUPPORTED (unchanged; eval-term units ×100)
- Over 51,539 dataset positions: cor(open-spots-black-queen − open-spots-white-queen,
  result) grows to **−0.32 at ply 30–39**, −0.20…−0.28 late (negative = more open spots on
  my queen ⇒ I lose). In eval-neutral positions (|eval|<500 Value units) the open-spot diff
  still predicts the winner: ply 50–59 mean result −0.45 vs +0.09; ply 30–39 −0.13 vs +0.26.
- "Fillers" metric (how many of the enemy queen's free spots I can fill next move):
  weak mid-game (0.0–0.07), **0.27 at ply 50+** — a late-game tempo term.
- Add `race = w(ply)·(open_mine − open_enemy)` plus the fillers term to `evaluate_board`;
  weight ramp like `queen_safety_factor`. Cost is low (a few neighbour scans per eval;
  no eval cache in C++, so keep it cheap). Note: C++ has no `count_queen_spots` helper
  (that was Julia-only) — compute free spots from `all_neighs(queen_pos)` directly.

## Historical added ideas (for the C++ engine)

### Idea 5 — delta pruning in qsearch, with C++-unit bounds
Prune a noisy move when `stand_pat + gain_bound(category) + margin <= alpha`. Use the
measured bounds above: cover-enemy-queen 3200, place-adjacent-own-queen 2500, pin 2000,
queen-unblock 2500, everything else 6000 (observed max single-move swing 5893). A single
global margin of ~6000 is safe; per-category bounds prune much more. (Aspiration
`start_spread = 400` is consistent with typical quiet-eval noise of a few hundred.)

### Idea 6 — always search immediate-surround moves at qsearch leaves
Frequency of positions where the side to move has an immediate winning surround:
0.35 % at ply 10–19, 3.4 % at 20–29, 8.0 % at 30–39, **~10 % at ply 40–69**. At a
`depth_to_go <= 0` leaf these were invisible in the baseline (the leaf just evaluated; note
`evaluate_board` does return `CHECK_MATE − search_depth` on gameover, but only if the search
actually reaches the winning node). The original proposal was to always generate moves that fill the enemy
queen's last free spot (cheap check: count empty neighbours of the enemy queen == 1).

## Original recommendations (ranked)

These proposals are preserved for context; current implementation status is listed above.

1. **Implement qsearch in `intsect-engine/src/search.cpp`** (Ideas 1+6): at the leaf branch
   (search.cpp:199) call a `qsearch(board, data, shared_data, qdepth_left)` that does
   stand-pat (`evaluate_board`) with beta-cutoff/alpha-raise, then recurses over noisy
   moves only (the 4 classes + placements adjacent to own queen + immediate-surround moves),
   with TT probe/store (depth-0 entries), killer + TT-move ordering, qdepth cap 8–12, and
   delta pruning per Idea 5. Move classification is easy from `Action{kind, from, to, tile}`
   (`ActionKind::MOVE/CLIMB/PLACEMENT/PASS`, `action.hpp:7`); pinning via `board.ispinned`
   after `update_ispinned_general(board)`.
2. **Add the queen-race/tempo term to `evaluate_board`** (Idea 4).
3. **Smooth the eval cliffs** (Idea 3) once qsearch exists.
4. **Skip Idea 2** — no measured signal.

Experiment scripts: Julia — `C:\tmp_qexp\exp_*.jl`; C++ verification binary —
`C:\tmp_qexp\exp_cpp_noise.cpp` (compile: clang++ -std=c++23 with
`-I intsect-cpp/intsect-engine/include` + spdlog include, linking the engine .cpp sources
directly).
