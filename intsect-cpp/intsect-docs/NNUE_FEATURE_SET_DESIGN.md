# NNUE Feature Set Design for Hive

> Design document for replacing/augmenting the handcrafted evaluation in `intsect-cpp/intsect-engine/src/evaluate.cpp` with an NNUE (Efficiently Updatable Neural Network) evaluation.

## Background: What is NNUE?

NNUE is a neural network architecture designed for fast CPU inference inside alpha-beta search. Core principles:

1. **Sparse inputs** (~0.1-10% density) — few active features per position
2. **Incremental updates** — a move changes few inputs; the first layer is cached in an *accumulator* and updated by adding/removing weight columns, not recomputed
3. **Quantized inference** — int8/int16 arithmetic leveraging CPU SIMD

NNUE is a **framework**, not a fixed architecture. Layer sizes and feature sets are design choices. Stockfish's `HalfKP[40960]→256×2→32→32→1` is their choice for chess; Hive needs its own.

## Why Queen-Centric (the HalfKP analogy)

In chess NNUE, every HalfKP feature includes the king's location because:

- **Piece values are context-dependent on king position** — a pawn on e5 means different things depending on where both kings are
- **King safety dominates evaluation** (~70-80% of chess eval)
- **The king moves rarely** — cheap incremental updates (king move = full refresh, but rare)
- **Two perspectives** (white king / black king) enable tempo awareness

Hive's queen serves the same role: surrounding the queen wins, queen safety dominates the eval, and the queen moves relatively rarely compared to ants/spiders.

## Hive Strategic Knowledge (from "Play Hive Like a Champion" + current eval)

### Three Keys to Victory

| Key | Meaning | Feature encoding |
|---|---|---|
| **Mobility** | Freedom of movement (One Hive + Freedom to Move rules). Control the outside; interior bugs get trapped. | Free neighbor count, pinned status, perimeter vs interior |
| **Tempo** | Not wasting moves. Place-vs-play decision. Games decided by 1 tempo. | Ply bucket, side to move, direct-drop threats |
| **Strength** | Enough bugs available to surround (need 6). | Pieces in hand, mobile piece count |

### Key Tactics → Features

| Tactic | What it is | Feature signal |
|---|---|---|
| **Pin** | One Hive rule renders enemy bug immobile | `is_pinned` per piece |
| **Cover** | Beetle on top immobilizes + flips placement color | Height ≥ 2, top color |
| **Block** | Occupy key space to prevent enemy approach | Adjacency to queen |
| **Direct Drop** | Covered queen → place adjacent (tempo gain) | Queen covered + empty neighbors |
| **Ring/Elbow/Pocket** | Structural formations affecting mobility | Local connectivity (via pinned + free neighbors) |

### Piece-Specific Strategy

- **Ants**: most mobile; keep on outside, don't trap early
- **Spiders**: limited (exactly 3 steps); place early
- **Hoppers**: need straight-line alignment; place with purpose
- **Beetles**: powerful on top (cover), slow on ground
- **Queen**: mobility = escape routes; covered queen = losing

### Symmetries in Hive

- **Translational**: absolute board position irrelevant (unbounded grid) — only *relative* configuration matters
- **Rotational**: 6-fold hex symmetry, plus mirror symmetry (12 symmetries in total) → handle via training-time augmentation
- **Color**: white/black swap with tempo adjustment

## Design Iterations

### Draft 1: Naive queen-relative (REJECTED)
`Feature = (bug_type, color, dist_to_queen, dir_to_queen, height, pinned)`
- Distance+direction doesn't uniquely identify hex positions; loses too much spatial info.

### Draft 2: Absolute position (REJECTED)
`Feature = (bug_type, color, absolute_x, absolute_y, ...)`
- Violates translational symmetry; hive can be anywhere on the unbounded grid.

### Draft 3: Local neighborhood + global (BASIS)
Queen-centric neighbor features + piece-centric attributes + pairwise + global.
- Too high-dimensional in piece-centric cross-products; refined in Draft 4.

### Draft 4: Split into independent groups (REFINED)
Split piece-centric cross-products into separate one-dimensional feature groups. Reduced from ~8,600 to ~1,300 features.

### Draft 5: Final (CURRENT)
Addressed incremental update cost, bug-number indistinguishability, mosquito handling, height bucketing.

## Final Feature Set (1,271 features)

### Perspective and accumulator orientation

"Own"/"enemy" (`perspective` below) must **not** mean "side to move": the side to move flips every
ply, which would change every perspective-dependent feature on every move and force a full refresh.
Instead, compute the feature set twice from fixed color viewpoints, exactly like HalfKP:

- the **white accumulator** encodes the position with white as "own" and black as "enemy";
- the **black accumulator** encodes it with the colors swapped (same feature indices, same weights);
- at evaluation, concatenate `[stm accumulator, non-stm accumulator]` before the hidden layers.

Each accumulator is then only touched by features that actually changed, and the side to move is
expressed by the concatenation order. With this orientation G5 (`side_to_move`) is redundant and is
dropped from the count.

### Feature multiplicity

Bug numbers are collapsed (see Design Decisions), so several pieces can map to the same feature
index (e.g. three on-ground white ants all hit `P1(A, own, on_ground)`). Features are therefore
**count-valued**, not binary: the accumulator adds the weight column once per piece, and an update
adds/subtracts one column per piece that enters/leaves a feature. This keeps the "three ants on the
ground" information that a binary encoding would lose. The same applies to R1/R2 pair counts.

### A. Queen-Centric (~288 features)

For each queen (own + enemy perspective), for each of 6 neighboring cells:

| Group | Description | Size |
|---|---|---|
| Q1 | `(perspective, neighbor_idx, occupancy_type)` — what's on each neighbor cell | 2 × 6 × 17 = 204 |
| Q2 | `(perspective, neighbor_idx, height_bucket)` — height of occupied neighbor | 2 × 6 × 3 = 36 |
| Q3 | `(perspective, neighbor_idx, is_pinned)` — pinned status of occupied neighbor | 2 × 6 × 2 = 24 |
| Q4 | `(perspective, neighbor_idx, empty_neighbor_enemy_adjacent)` — direct-drop threat on empty cells | 2 × 6 × 2 = 24 |

- `perspective`: {own, enemy}
- `neighbor_idx`: {0-5} (6 hex directions)
- `occupancy_type`: {empty, Q, A, B, G, S, M, L, P} × {own, enemy} = 17 values (bug numbers collapsed — all ants equivalent)
- `height_bucket`: {ground(1), level2(2), level3+(3+)}

### B. Piece-Centric (~384 features)

For each piece (bug numbers collapsed — all ants equivalent, all spiders equivalent, etc.):

| Group | Description | Size |
|---|---|---|
| P1 | `(bug_type, color, location_status)` | 8 × 2 × 5 = 80 |
| P2 | `(bug_type, color, is_pinned)` (on-board only) | 8 × 2 × 2 = 32 |
| P3 | `(bug_type, color, dist_to_own_queen_bucket)` | 8 × 2 × 5 = 80 |
| P4 | `(bug_type, color, dist_to_enemy_queen_bucket)` | 8 × 2 × 5 = 80 |
| P5 | `(bug_type, color, free_neighbors_bucket)` | 8 × 2 × 7 = 112 |

- `location_status`: {in_hand, on_ground, on_top_l2, on_top_l3plus, underground}
- `dist_*_queen_bucket`: {is_queen, adjacent, near(2-3), far(4+), queen_not_placed}
- `free_neighbors_bucket`: {0, 1, 2, 3, 4, 5, 6}

### C. Pairwise (~512 features)

| Group | Description | Size |
|---|---|---|
| R1 | `(bug_type_A, color_A, bug_type_B, color_B)` — adjacent pairs | 16 × 16 = 256 |
| R2 | `(covering_type, covering_color, covered_type, covered_color)` — cover relationships | 16 × 16 = 256 |

### D. Global (87 features)

| Group | Description | Size |
|---|---|---|
| G1 | `(color, bug_type, in_hand_count_bucket)` — {0,1,2,3+} | 2 × 8 × 4 = 64 |
| G2 | `(color, mobile_count_bucket)` — {0,1,2,3,4,5+} | 2 × 6 = 12 |
| G3 | `(own_queen_covered, enemy_queen_covered)` | 4 |
| G4 | `(ply_bucket)` — {0-10, 11-20, ..., 61+} | 7 |

(G5 `side_to_move` was removed; it is encoded by accumulator order, see "Perspective and accumulator
orientation".)

### Summary

| Group | Features | Active/position |
|---|---|---|
| A. Queen-centric | 288 | ~24 |
| B. Piece-centric | 384 | ~110 |
| C. Pairwise | 512 | ~60-80 |
| D. Global | 87 | ~20 |
| **Total** | **1,271** | **~215-235 (~17-18% density)** |

The density is higher than the "~0.1-10%" typical of chess NNUE. It is still cheap to *update*
(only changed features are touched), but a full refresh costs ~220 column additions. If refresh cost
shows up in profiles, the pairwise groups (C) are the first candidates to shrink.

## Recommended Architecture

```
Input: 1,271 sparse count-valued features, computed once per color viewpoint
  → Feature Transformer: Linear(1271 → 128), shared weights, one accumulator per color
  → Concatenate [side-to-move acc, other acc] (256 values) + ClippedReLU
  → Hidden: Linear(256 → 32) + ClippedReLU
  → Hidden: Linear(32 → 32) + ClippedReLU
  → Output: Linear(32 → 1)
```

- **128×2 feature transformer**: small enough for fast incremental updates (128 int16 adds per feature change); the two halves are the white-viewpoint and black-viewpoint accumulators, ordered by side to move, like HalfKP's two king perspectives
- **32→32 hidden**: standard NNUE size; enough capacity to combine features into tactical patterns without overfitting on 140K games
- **No convolutions**: NNUE uses fully-connected layers only; spatial relationships are hand-encoded into features

## Incremental Update Cost

| Move type | Features changed | Accumulator ops |
|---|---|---|
| Placement | P1, Q1-Q4 (if adjacent to queen), R1, G1, G4 | ~10-20 column updates |
| Move (slide) | P1, P3-P5 (old+new), Q1-Q4 (if near queen), R1 | ~15-30 column updates |
| Climb | P1 (height), Q2 (if on queen), R2 (cover) | ~10-20 column updates |
| Queen move | Q1-Q4 (all neighbors), P3-P4 (all pieces) | **Full refresh** (~220 updates) |
| Queen placement | Q1-Q4 (all neighbors), P3-P4 (all pieces: `queen_not_placed` → real bucket) | **Full refresh** |

Queen moves and placements trigger a full refresh — the same tradeoff as king moves in chess HalfKP.

**Non-local changes the table above does not show.** Several features depend on global or
neighborhood state, so a move can change features of pieces it never touched:

- **Pins (P2, Q3)** follow the One Hive rule: moving or placing one piece can pin or unpin pieces
  anywhere in the hive.
- **Free neighbors (P5)** change for every piece adjacent to the source or destination cell.
- **Mobile count (G2)** is global.

So the update cannot be derived from the move alone. Compute the affected pieces' old and new
features (pins come from the board's existing pin computation) and apply the difference. Budget this
diff, not the raw column updates, when estimating cost.

**Search integration.** `Board::do_action`/`undo` are used throughout the search, so the
accumulators need a per-ply stack (push on `do_action`, pop on `undo`) instead of being recomputed
from scratch. Null moves only change the side to move, which is expressed by accumulator order, so
they need no accumulator update.

## Design Decisions

1. **Bug numbers collapsed**: All ants (A1/A2/A3) are strategically interchangeable. Treating them identically reduces features and matches strategic reality. Same for spiders, beetles, grasshoppers.

2. **Mosquito as own type**: Don't encode "mosquito-as-X" mimicry explicitly — too complex for incremental updates. Let the network learn mosquito value contextually.

3. **Height in 3 buckets**: ground (h=1), level 2 (h=2), level 3+ (h≥3). Captures the strategic distinction (can slide vs immobilizes vs deep stack) without fine-grained detail.

4. **Rely on `ispinned` for pin detection**: Full One Hive connectivity is global and expensive. The existing `ispinned` computation captures the tactical essence.

5. **Symmetry augmentation at training time**: Instead of canonicalizing features at inference (complex), transform every training position by the 12 symmetries of the hex grid (6 rotations × optional mirror) and add them as samples. Only the direction-dependent groups (Q1-Q4, via `neighbor_idx`) change under these transforms; all other groups are direction-free, so augmentation only teaches invariance for the queen-neighborhood features.

6. **No absolute positions**: Hive is played on an unbounded grid. Only relative configuration matters.

## Mapping to Current Handcrafted Eval

| Current eval term (`evaluate.cpp`) | NNUE feature group |
|---|---|
| `evaluate_queen_safety` (free spots, enemy neighbors, covered queen) | Q1, Q2, Q3, Q4, G3 |
| `top_of_hive_score` | P1 (on_top), R2 (cover), Q2 |
| `piece_freedom_score` | P5 (free neighbors), P2 (pinned) |
| `pieces_in_hand_penalty` | G1, P1 (in_hand) |
| `queen_fillers` (tempo) | Q4, P3, P4 |
| Ply-ramped weights | G4 (ply bucket) |

Every handcrafted term has a corresponding feature group. The NNUE can learn these relationships plus interactions the handcrafted eval misses.

## Training Data

- **Source**: `intsect-cpp/intsect-data/positions/dataset.csv` (~140K UHP games with results)
- **Labels**: Primarily search scores from deeper searches, blended with the game result (WDL). Training only on the current handcrafted eval would cap the network near the handcrafted eval's strength; use it at most for bootstrapping.
- **Correlation**: Positions from the same game are strongly correlated, and ~140K games is modest. Sample a limited number of positions per game, and split train/validation **by game**, not by position, so validation loss is not inflated by near-duplicate positions.
- **Augmentation**: 12× symmetry transforms per position (6 rotations × mirror)
- **Format**: Custom binary or adapted bulletformat

## Tools

- **Trainer**: [official-stockfish/nnue-pytorch](https://github.com/official-stockfish/nnue-pytorch) (PyTorch) or [Bullet](https://github.com/jw1912/bullet) (Rust/CUDA). Both ship chess-specific input features and data loaders; Hive needs a custom feature set and data format in either.
- **Quantization**: Follow Stockfish's int16 accumulator + int8 layers scheme

## References

- [NNUE — Wikipedia](https://en.wikipedia.org/wiki/Efficiently_updatable_neural_network)
- [NNUE architecture — official-stockfish/nnue-pytorch docs](https://github.com/official-stockfish/nnue-pytorch/blob/master/docs/nnue.md)
- "Play Hive Like a Champion" by Randy Ingersoll (in `data/`)
- Current eval: `intsect-cpp/intsect-engine/src/evaluate.cpp`
- Quiescence search report: `data/QUIESCENCE_SEARCH_REPORT.md`
