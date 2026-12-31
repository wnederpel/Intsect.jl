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

[[nodiscard]] inline constexpr bool should_store_tt_result(int depth_to_go,
                                                           std::size_t q_search_depth) noexcept {
    return depth_to_go >= 1 || q_search_depth == 0;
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