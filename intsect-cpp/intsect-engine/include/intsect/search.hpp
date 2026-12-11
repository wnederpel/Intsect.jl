#include "intsect/board.hpp"
#include "transposition_table.hpp"

#include <cstddef>

namespace intsect {

inline constexpr std::size_t KILLERS_PER_PLY = 2;
static_assert(KILLERS_PER_PLY > 0);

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