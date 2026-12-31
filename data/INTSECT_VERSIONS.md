# Unreleased
- Store bottom-path depth-0 qsearch results in the TT; deeper qsearch and game-over/stand-pat early returns remain unstored.
- Keep bottom-path depth-0 `PASS` entries for score reuse and stop PV extraction quietly on `PASS`.
- Update quiescence documentation to match current search and evaluation behavior.
- Fix aspiration-window growth: a fail-low/fail-high now widens the window ×3 (capped at `MAX_SCORE`) instead of jumping straight to the full window (`std::max` → `std::min`).

# 1.0
first cpp version
- introduced transposition table
- introduced null move pruning

# 1.1
aspiration window + killer move

# 1.2 
small improvements to eval

# 1.3
Implement first version of quiescence search.
bug fixes

# 1.4
Add late move reductions
