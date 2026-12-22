#include "intsect/board.hpp"
#include "transposition_table.hpp"

#include <cstddef>

namespace intsect {

// With the same-side lookup at search_depth - 2 (see minimax), each node effectively sees killers
// from two plies, so 4 slots per ply gives up to 8 killer candidates per node.
inline constexpr std::size_t KILLERS_PER_PLY = 4;
static_assert(KILLERS_PER_PLY > 0);

// Qsearch depth cap (flat). At typical time limits the main search reaches depth 3-5,
// so a flat cap of 1 catches immediate tactics without a node explosion.
inline constexpr std::size_t MAX_Q_SEARCH_DEPTH = 1;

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