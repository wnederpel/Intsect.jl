#include "intsect/board.hpp"
#include "intsect/evaluate.hpp"
#include "transposition_table.hpp"

#include <algorithm>
#include <cstddef>

namespace intsect {

// Killer slots per ply. minimax only consults the killers stored at the current search_depth.
inline constexpr std::size_t KILLERS_PER_PLY = 4;
static_assert(KILLERS_PER_PLY > 0);

// Qsearch depth cap. This is modified by some formula based on search depth in search.cpp
inline constexpr std::size_t MAX_Q_SEARCH_DEPTH = 1;

// Search depths (MinimaxData::depth_to_go, TT entry depths) are fixed-point
// quarter-plies: one ply = DEPTH_PLY units. This lets LMR reduce by fractional
// amounts (1.5 / 1.75 plies) that accumulate along the search path. A node with
// less than one full ply remaining (depth_to_go < DEPTH_PLY) goes to qsearch.
inline constexpr int DEPTH_PLY = 4;

// LMR reduction cost in quarter-plies: a reduced move costs 3 plies of
// depth_to_go (1 normal + 2 extra). The three variant proved best in owner
// testing, so this cost is now global for all variants.
inline constexpr int LMR_COST = 12;

[[nodiscard]] inline constexpr bool should_store_tt_result(
    int depth_to_go, std::size_t q_search_depth) noexcept {
    return depth_to_go >= DEPTH_PLY || q_search_depth == 0;
}

struct AspirationConfig {
    static constexpr Value start_spread = 400;
    static constexpr int increase_numerator = 6;
    static constexpr int increase_denominator = 2;
};

// Widen the root aspiration window after a fail-low/fail-high, saturating at MAX_SCORE.
[[nodiscard]] inline constexpr Value next_aspiration_delta(Value delta) noexcept {
    return Value(std::min(int(delta) * AspirationConfig::increase_numerator /
                              AspirationConfig::increase_denominator,
                          int(MAX_SCORE)));
}

struct SearchConstants {
    // Constants that are relevant to the search but are static during the search
};

struct SearchVariables {
    // Variables that are relevant to the search and will vary over the search
    int depth;
    float alpha;
    float beta;
};

Action get_best_action(Board& board, float time_limit_s, TranspositionTable& TT);

Action timed_iterative_deepening(Board& board, float time_limit_s, TranspositionTable& TT);

Action iterative_deepening(Board& board, float time_limit_s, TranspositionTable& TT);

} // namespace intsect