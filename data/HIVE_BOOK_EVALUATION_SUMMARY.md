# *Play Hive Like a Champion* — chapter notes for evaluation

Based on Randy Ingersoll, *Play Hive Like a Champion: Strategy, Tactics and Commentary*, second edition (2013). Page numbers below are the book's printed page numbers. These are paraphrased notes, not a substitute for the book.

## Chapter-by-chapter

### Introduction and foreword
Introduce Hive as a two-player strategy game and give the designer's perspective. No direct evaluation guidance.

### 1. Basic Rules (pp. 1–4)
Explains the win condition, opening/placement rules, movement constraints, and piece counts. The key evaluation fact is that a win is about surrounding the opposing Queen, while movement and placement are constrained by the One Hive and Freedom to Move rules.

### 2. The Bugs (pp. 5–14)
Brief profiles of the standard bugs and expansions. Their abilities are not interchangeable: Ants offer broad mobility, Beetles climb and cover, Grasshoppers jump gaps, Spiders have a constrained path, and the Queen is slow; Mosquito, Ladybug, and Pillbug add context-sensitive movement or displacement. For evaluation, piece value should depend on what a piece can do in its current position, not just its type.

### 3. Notation (pp. 15–18)
Explains notation for naming pieces, spaces, and recorded moves. Useful for reading the book's examples, otherwise little direct evaluation guidance.

### 4. Common Hive Formations (pp. 19–24)
Defines gates, doors, rings, elbows, and pockets. These shapes affect sliding access, mobility, and which bugs or spaces can be reached. A position's geometry matters beyond the number of adjacent pieces.

### 5. Strategy in the Hive (pp. 25–32) — **high relevance**
The central framework is **mobility, tempo, and strength**: reach useful spaces, do so before the opponent, and retain enough effective bugs to complete the attack. The book treats attack versus defense and placing a new bug versus moving an existing one as contextual trade-offs, not fixed rules. It emphasizes bringing the Queen in early enough to avoid restricting later options; in the endgame, the important question is whether enough usable bugs and tempi remain to surround the enemy Queen. Opening, midgame, and endgame priorities therefore differ.

### 6. Elementary Tactics (pp. 33–66) — **high relevance**
Five tactical ideas:
- **Pin:** immobilize an opposing bug by exploiting the movement rules. A pin is useful only while it constrains something valuable; pins can be replaced or released.
- **Cover:** a Beetle covering the enemy Queen can make escape difficult and enable direct placements beside it.
- **Block:** deny access to an important space or route, often as a defensive answer to an attack.
- **Fill:** occupy an escape or access space to complete a surround or shut down a route.
- **Bug placement:** a placement can self-pin a piece, preserve or destroy future routes, and determine which spaces remain available.

These tactics suggest evaluating consequences (mobility lost, escape routes removed, threats enabled), not merely counting pins, occupied neighbors, or stacks.

### 7. Advanced Tactics (pp. 67–208) — **very high relevance**
The longest and richest strategy chapter. It covers counting whether each side has enough usable bugs to force a win; defending the Queen; controlling placements and counterattacking; shutouts; rings and playing for a draw; squeezes and forced moves; Grasshopper routes; two-Beetle attacks; Spider use; tempo races; Mosquito conversion; Ladybug and Pillbug tactics; psychology; and a return to pin tactics.

The recurring evaluation themes are:
- **Threat feasibility:** count not only empty Queen-neighbor spaces but whether a side can actually reach and fill them in time.
- **Tempo/race:** compare how soon attacks can be completed and whether a player must spend a turn responding. One move can change who has the initiative.
- **Mobility denial:** a shutout or squeeze can be decisive even before the Queen is surrounded.
- **Queen defense and escape:** preserve routes or rescue options where useful, and recognize when a defensive shape is about to fail.
- **Draw and ring awareness:** a ring is not automatically bad or good; assess who controls how it can be broken and whether a draw serves the player.
- **Piece-specific tactics:** Beetle access to the hive top, Grasshopper jumps, Spider routes, and Pillbug displacement are situational resources. Their value depends on access and timing.

### 8. Beginners' Mistakes (pp. 209–222) — **high relevance**
Warns against misusing Ants, allowing a surrounded Queen to escape, making a ring carelessly, wasting opening tempo, failing to defend one's own Queen, and allowing a shutout. These are useful counterexamples for checking that an evaluator does not reward apparent activity while overlooking escape, tempo, or mobility traps.

### 9. Opening Theory (pp. 223–228)
Discusses elbow, inline, and other opening structures, their critical spaces, and how the first placements shape subsequent options. Relevant chiefly in early positions; a general evaluator should avoid hard-coding an opening preference that stops mattering once the position develops.

### 10. Appendices (pp. 229 onward)
Provides movement guidance for bugs atop the hive, descriptions of additional bugs, and a game index. The movement appendix is useful for stacked-piece mobility; the expansion-bug appendix is relevant only for variants that include those pieces.

## Evaluation-function takeaways

### Useful state features suggested by the book
1. **Queen danger, with escape and attack capability.** Count open exits, enemy-controlled/occupiable exits, and allied escape or rescue options. Also estimate whether the attacker can reach and fill threatened spaces; a static adjacent-piece count can misread both danger and defense.
2. **Effective mobility for both sides.** Distinguish movable pieces and useful destinations, including stack-level movement and bugs whose mobility is constrained by their type. Rewarding all unpinned pieces equally misses the difference between a mobile Ant and a piece with no useful route.
3. **Mobility suppression.** Value pins, blocks, fills, and shutouts by the opposing actions they actually prevent. Re-evaluate when a pin can be released or replaced; a pinned piece's strategic cost depends on its role and the alternatives available.
4. **Tempo and threat timing.** Estimate turns to complete an attack versus the opponent's attack or defense, including forced responses. This is especially important near a Queen surround; an equal-looking static position can be lost if one side is a move behind.
5. **Remaining strength and deployment options.** Consider which bugs remain in hand, their relevant abilities, and whether there are productive placements left. This value should vary with game phase and position rather than applying a uniform penalty for every unplayed piece.
6. **Access and geometry.** Track control of critical gates, routes, outside access, and important empty spaces. Rings, elbows, and pockets alter future mobility and placement access even if piece counts are unchanged.
7. **Stack and special-piece utility.** Beetle height and access near a Queen can be a strong attacking or defensive resource, but top-of-hive presence alone is not the whole story. Evaluate whether it can move, cover, or create a direct threat. Treat Mosquito, Ladybug, and Pillbug capability as position-dependent.
8. **Draw-sensitive outcomes.** Detect positions where a ring or forced repetition/draw is available and assess whether it favors the side to move.

### Practical cautions
- Make danger phase-sensitive: Queen safety matters increasingly as the attack becomes feasible, while early development and mobility can dominate before then.
- Avoid double-counting correlated signals (for example, a pin and the mobility reduction it causes) and avoid rewarding mobility that exposes one's own Queen.
- Prefer tactical, reachable threats over raw potential. The book repeatedly distinguishes a real attack from a superficially threatening arrangement.
- Treat these as candidate features to test, not book-provided numeric weights. The book is qualitative and does not prescribe an evaluation formula.

### Relation to the current Julia evaluator
The C++ evaluator in `intsect-cpp/intsect-engine/src/evaluate.cpp` now measures legal movement options for both sides, whether those options or legal placements can reach empty spaces beside the opposing Queen, and the Queen's legal moves or rescue options. Queen danger and remaining-piece penalties use the number of deployed pieces as a board-state phase signal. Pieces on top of the hive score when they have nearby attacking or defensive relevance rather than for height alone. The book is qualitative and does not prescribe calibration values; the weights still need playing-strength measurement.
