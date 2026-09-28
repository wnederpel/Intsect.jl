#pragma once

#include "intsect/board.hpp"

namespace intsect {

// Initial evaluation heuristic from the side to move.
float evaluate_board(Board& board);

} // namespace intsect
