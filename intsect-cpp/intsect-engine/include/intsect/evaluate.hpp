#pragma once

#include "intsect/board.hpp"

#include <limits>

namespace intsect {

inline constexpr i16 MAX_SCORE = std::numeric_limits<i16>::max();
inline constexpr i16 MIN_SCORE = -MAX_SCORE;

// Initial evaluation heuristic from the side to move.
i16 evaluate_board(Board& board);

} // namespace intsect
