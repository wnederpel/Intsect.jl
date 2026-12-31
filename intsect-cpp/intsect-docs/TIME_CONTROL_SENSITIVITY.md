# Time Control Sensitivity: Engine Decisions That May Flip With Time Control

> Date: 2026-12-30
> Author: Vibe (engineering agent)
> Status: Reference list for later review. No code changes. Depth numbers measured on the dev
> laptop, 5 positions from `starting_positions.txt`, single run each — indicative, not a baseline.

---

## Table of Contents

1. [Measured Depth vs. Time Control](#1-measured-depth-vs-time-control)
2. [How to Read This List](#2-how-to-read-this-list)
3. [Depth-Gated Search Heuristics](#3-depth-gated-search-heuristics)
4. [Window, Bound, and TT Machinery](#4-window-bound-and-tt-machinery)
5. [Evaluation Choices](#5-evaluation-choices)
6. [Move Ordering Choices](#6-move-ordering-choices)
7. [Time Management and Measurement Infrastructure](#7-time-management-and-measurement-infrastructure)
8. [Recent Changes Whose Verdicts Are TC-Sensitive](#8-recent-changes-whose-verdicts-are-tc-sensitive)
9. [External Evidence](#9-external-evidence)
10. [Recommended Protocol](#10-recommended-protocol)
11. [Late move reductions](#11-late-move-reductions)

---

## 1. Measured Depth vs. Time Control

Fully completed iterative-deepening iterations, 5 positions from `starting_positions.txt`
(first 5 lines), `newgame Base+MLP;InProgress;white[1];<position>` + `bestmove time <t>`.

| Time limit | Debug/ASan build | Release build |
|---|---|---|
| 0.025 s | 2, 2, 3, 3, 3 | 3, 3, 4, 4, 4 |
| 0.05 s | — | 3, 3, 4, 4, 4 |
| 0.1 s | 3, 3, 3, 4, 4 | 4, 4, 4, 4, 4 |
| 0.5 s | 3, 4, 4, 4, 5 | 4, 5, 5, 5, 6 |
| 2.0 s | 4, 5, 5, 5, 5 | 5, 5, 6, 6, 6 |

Methodology notes:

- Release builds compile spdlog out (`SPDLOG_ACTIVE_LEVEL=OFF`, see `CMakeLists.txt`), so the
  release numbers were measured with a temporary `std::cout` depth print in
  `iterative_deepening` (since reverted; the release binary was rebuilt clean afterwards).
- Debug numbers include ASan and per-iteration PV-extraction logging, so they are a pessimistic
  lower bound. Release is the number that matters for arenant work.
- Scaling is roughly logarithmic: 80x more time (0.025 s → 2 s) buys only ~2 plies. A 2-4x TC
  difference (0.025 vs 0.05 s) barely moves depth at all.

## 2. How to Read This List

Each item below is a **choice** (algorithm, parameter, or methodology decision) whose
keep/reject verdict — measured via arenant at the current 0.025/0.05 s per move — may come out
different at a longer time control (e.g. ~1-2 s/move, which is what "1 minute per game" works
out to for a 40-60 move game). The mechanism is usually one of:

- **Depth gates**: the code path only executes above a certain remaining depth, so short-TC
  matches barely exercise it (see section 1 for what depth each TC reaches).
- **Eval-vs-search balance**: at shallow depth, eval accuracy and move ordering dominate
  (there is no depth to search errors away); at deeper depth, pruning/search quality dominates.
- **Fixed overheads**: per-move constant costs are a large fraction of a 25-50 ms budget but
  negligible at 1-2 s.

## 3. Depth-Gated Search Heuristics

| Choice | Location | Gate | Reached at current TCs? | Validate at |
|---|---|---|---|---|
| PVS null-window scout + re-search | `search.cpp` minimax move loop (`action_i > 0 && depth_to_go > 3`) | root depth ≥ 4 | Marginal: fires at the root on ~half of positions at 0.025-0.05 s; essentially never below the root | ≥ 0.5 s/move |
| Null-move pruning (R=3) | `search.cpp` (`!is_pv && depth_to_go >= 3`) | root depth ≥ 4 (fires below root only) | Marginal at 0.025-0.05 s | ≥ 0.5 s/move |
| Consecutive-null-move guard (`previous_move_was_null`, currently a TODO, never read) | `search.cpp` `MinimaxData` | only matters when null-move fires | Not exercised at 0.025-0.05 s | ≥ 0.5 s/move, after implementing the guard |
| Qsearch cap growth (+1 per 6 plies past depth 2, base `MAX_Q_SEARCH_DEPTH = 1`) | `search.cpp` top of `minimax`, `search.hpp` | `search_depth` ≥ 8 | **Never** — not reached even at 2 s/move (depth 5-6); extrapolation suggests tens of seconds per move | Fixed-depth tests at depth 8+, or very long TC |
| Killer table (4/ply) | `search.cpp` `KillerTable` | any depth, but cutoffs compound with depth | Fires, but impact grows with depth | ≥ 0.5 s/move |

Why it matters: a change to any of these can look neutral (or noisy) at 0.025-0.05 s simply
because the code barely runs, then become a clear win or loss at 1-2 s/move. Conversely a
change that helps only shallow nodes can look great at 0.025 s and do nothing later.

## 4. Window, Bound, and TT Machinery

| Choice | Location | Why TC-sensitive |
|---|---|---|
| Aspiration windows (`start_spread = 400`, growth 6/2) | `search.hpp` `AspirationConfig`, `iterative_deepening` | Score noise vs. window width changes with depth; fail-high/low re-searches cost relatively more at short TC where each iteration is cheap. The `TODO` in `iterative_deepening` already flags re-evaluation "when search is stable". |
| PVS re-search condition (`new_score > alpha && new_score < beta`) and window restore | `search.cpp` minimax move loop | Only executes when the scout fires (root depth ≥ 4) — see section 3. Correctness of the restore (`new_data.alpha = -1 * d.beta`) is only stressable at depth ≥ 4. |
| TT bound usage (EXACT/LOWER/UPPER cutoffs, `overwrite_if_better`, generation ageing) | `search.cpp` TT probe/store, `transposition_table.hpp` | TT hit rate and saturation scale with nodes searched; 512 MB is far from full at 0.025 s/move but fills at long TC. Replacement-policy verdicts can flip. |
| Mate-score ply adjustment (`mate_score_to_tt/from_tt`, `CHECK_MATE − search_depth`) | `search.cpp` top, `evaluate.hpp` | Mate distances only appear at depth; short-TC matches rarely see mate scores at all. |
| TT stores raw (non-mate) scores while eval is ply-ramped | `search.cpp` TT store vs `evaluate_board(board, search_depth)` | An EXACT TT hit at a different ply returns a score computed with a different eval ramp. The inconsistency grows with the depth spread between store and probe, i.e. with TC. |

## 5. Evaluation Choices

| Choice | Location | Why TC-sensitive |
|---|---|---|
| Ply-ramped queen safety (free spots, enemy/climber neighbors, covered-queen penalty) | `evaluate.cpp` (`evaluate_board` takes `search_depth`) | The eval function itself changes with depth — a weight tuned at depth 3 is being applied to a different function at depth 6. |
| Pieces-in-hand penalties, late-game queen fillers, pillbug/mosquito bonuses | `evaluate.cpp` | Late-game terms only matter in positions deep into games; short-TC arenant games from ten-ply openings may rarely reach them, and shallow search undervalues them. |
| Eval tuning methodology (Texel/SPSA against `intsect-data/positions/dataset.csv`) | skill §5, `data/` notes | Eval matters most at short TC (less search to correct it); a eval gain measured at 0.025 s may shrink at 1-2 s/move, and vice versa for search-heavy changes. Judge eval changes by matches at more than one TC. |

## 6. Move Ordering Choices

| Choice | Location | Why TC-sensitive |
|---|---|---|
| TT-move-first + root second-best ordering | `search.cpp` `prioritize_action` | Ordering matters most when depth is shallow (fewer nodes to recover from a bad first move); its relative value shrinks as depth grows and other cutoffs dominate. |
| Killers persisting across iterative-deepening iterations (recent change: removed per-iteration `killers.clear()`) | `search.cpp` `iterative_deepening` | More iterations complete at long TC, so cross-iteration killer reuse grows with TC; verdict at 0.025 s (few iterations) understates it. |
| History heuristic / counter-move tables (absent) | skill §4 lever 1 | Classic ordering levers whose payoff is depth-dependent; if added, evaluate at ≥ 0.5 s/move. |
| `is_pv = d.is_pv && action_i == 0` (replaced `first_searched_action`) | `search.cpp` minimax move loop | Edge case (buffer[0] skipped via failed `do_action` or qsearch PASS) changes which node is treated as PV; only reachable at depth ≥ 4 with the scout active. |

## 7. Time Management and Measurement Infrastructure

| Choice | Location | Why TC-sensitive |
|---|---|---|
| Arenant TC policy: 0.01 s routine / 0.05 s final validation | engine-perf skill §6, repo `AGENTS.md` | Per section 1, both TCs sit at root depth 3-4 — below or at the edge of every depth gate in section 3. "Final validation" at 0.05 s does not validate depth-gated changes. |
| Release-build rule for short-TC matches | engine-perf skill §6 | Debug/fast builds pay ~43 ms/move logging overshoot + ~37 ms `newgame` TT clear — the same order as the entire 25-50 ms budget. Short-TC results from non-release builds measure the overhead, not the engine. |
| Only completed iterations count (time management) | `search.cpp` `iterative_deepening` | At 0.025 s often only 2-3 iterations complete, so results carry high variance; at 1-2 s many more iterations complete and the best move stabilizes. |
| Fixed-depth testing (`bestmove depth N`) | CLI — marked "not yet implemented" in `intsect-cpp/README.md` | The clean way to test search changes without time noise; currently unavailable, which forces all search testing through TC-sensitive timed matches. |
| Position set (`starting_positions.txt`, 1000 ten-ply positions) | arenant `--positions-file` | At different TCs the engines play different moves, so the position distribution mid-game drifts apart between TCs; short-TC results say less about long-TC midgame behavior. |

## 8. Recent Changes Whose Verdicts Are TC-Sensitive

Uncommitted working-tree changes on `lmr` (2026-12-30) that should be re-validated at a longer
TC before being trusted:

1. **PVS fix** — null window moved to `[−α−1, −α]` and re-search window restore
   (`new_data.alpha = -1 * d.beta`). Only executes at root depth ≥ 4; a 0.025-0.05 s arenant
   barely exercises it. Validate at ≥ 0.5 s/move.
2. **Scout threshold `action_i > 0`** (was `> 5`) and re-search condition
   `new_score > alpha && new_score < beta` — same gate as above.
3. **Killers persist across iterations** — see section 6.
4. **`is_pv = action_i == 0`** — see section 6.

## 9. External Evidence

- Fishtest (Stockfish) requires patches to pass at both STC and LTC because patches routinely
  pass short TC and fail long TC (more often that direction than the reverse):
  https://chessbio.com/term/Fishtest , https://github.com/official-stockfish/Stockfish/pull/1125
- General scaling (depth ~logarithmic in time; eval/ordering dominate at short TC, search/pruning
  at long TC): https://chessprogramming.org/Engine_Testing and TalkChess engine-testing threads.

## 10. Recommended Protocol

1. Keep 0.01-0.05 s arenant runs for routine screening (crashes, illegal moves, big eval or
   ordering wins) — cheap, and big effects replicate across TCs.
2. For any change touching a **depth-gated** item (section 3) or window/TT machinery
   (section 4), add a validation run at **0.5-2 s/move** on a subset (e.g. 25 positions ×
   2 reps) — this is the proxy for the real ~1 min/game use case.
3. For the qsearch cap formula specifically, use fixed-depth tests at depth 8+ once
   `bestmove depth N` is implemented; no realistic TC reaches it today.
4. Always arenant with **release builds** at short TCs (section 7).
5. Re-measure reached depth (section 1 methodology) after any large speed change — depth at
   fixed TC shifts, which silently moves which code paths a TC exercises.
6. When a short-TC and long-TC verdict disagree, trust the TC closest to actual play (~1-2
   s/move), and record both in the phase summary.

## 11. late move reductions

These only turn on at depth_to_go > 3. Should be tested if this should be turned on at depth_to_go > 2, and all the options should be tested with time control of 1 second.