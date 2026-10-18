#pragma once

#include "intsect/board.hpp"

#include <limits>

namespace intsect {

inline constexpr Value MAX_SCORE = std::numeric_limits<Value>::max();
inline constexpr Value MIN_SCORE = -MAX_SCORE;
inline constexpr Value CHECK_MATE = std::numeric_limits<Value>::max() - 100;

// Initial evaluation heuristic from the side to move.
Value evaluate_board(Board& board, usize search_depth);

} // namespace intsect
