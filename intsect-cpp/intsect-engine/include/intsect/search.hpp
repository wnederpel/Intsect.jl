#include "intsect/board.hpp"
#include "transposition_table.hpp"

#include <cstddef>

namespace intsect {

// With the same-side lookup at search_depth - 2 (see minimax), each node effectively sees killers
// from two plies, so 4 slots per ply gives up to 8 killer candidates per node.
inline constexpr std::size_t KILLERS_PER_PLY = 4;
static_assert(KILLERS_PER_PLY > 0);

// Qsearch depth cap. This is modified by some formula based on search depth in search.cpp
inline constexpr std::size_t MAX_Q_SEARCH_DEPTH = 1;

[[nodiscard]] inline constexpr bool should_store_tt_result(
    int depth_to_go, std::size_t q_search_depth) noexcept {
    return depth_to_go != 0 || q_search_depth == 0;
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