# AGENTS.md — Intsect.jl repo

**The engine that is up to date and actively worked on is the C++ code in `intsect-cpp/`**
(`intsect-cpp/intsect-engine/`, CLI in `intsect-cpp/intsect-cli/`, tests in `intsect-cpp/intsect-tests/`).
Build/run instructions: `intsect-cpp/README.md` (CMake presets `debug`/`fast`/`release`,
output in `intsect-cpp/build/<preset>/`).

**The Julia code at the repo root (`src/`, `scripts/`, `test/`, package `Intsect`) is legacy
reference only — do not extend or "fix" it as part of engine work.** It is kept for reference
and for cross-checking (perft, move generation, eval ideas). If you need to compare behavior,
treat `intsect-cpp` as the source of truth. Note the two are not identical: the C++ engine
scores in integer centipawn-like units (`Value = i16`, eval = `lround(score*100)`, see
`intsect-engine/src/evaluate.cpp`), has null-move pruning, aspiration windows and ply-adjusted
mate scores (`intsect-engine/src/search.cpp`), while the Julia code uses `Float32` scores
with `Inf32` mates.

Current engine work (as of 2026-04): quiescence search for the C++ engine is being
investigated — see `data/QUIESCENCE_SEARCH_REPORT.md` for findings and recommendations.
