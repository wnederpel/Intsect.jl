#include "intsect/evaluate.hpp"

#include <doctest/doctest.h>

using namespace intsect;

namespace {

void place(Board& board, int loc, Color color, Bug bug) {
    const u8 tile = tile_from_info(color, bug, 0);
    CHECK(board.do_action(Action::make_placement(loc, tile)));
}

} // namespace

TEST_CASE("Evaluation measures legal mobility and uses board-state phase") {
    Board board{Variant::MLP};
    CHECK(evaluate_board(board, 0) == 0);

    const int w_s1_loc = MID;
    const int b_s1_loc = apply_direction(w_s1_loc, Direction::E);
    const int w_q_loc = apply_direction(w_s1_loc, Direction::W);
    const int b_q_loc = apply_direction(b_s1_loc, Direction::E);
    const int w_a1_loc = apply_direction(w_q_loc, Direction::W);
    const int b_a1_loc = apply_direction(b_q_loc, Direction::E);

    place(board, w_s1_loc, Color::White, Bug::SPIDER);
    place(board, b_s1_loc, Color::Black, Bug::SPIDER);
    place(board, w_q_loc, Color::White, Bug::QUEEN);
    place(board, b_q_loc, Color::Black, Bug::QUEEN);
    place(board, w_a1_loc, Color::White, Bug::ANT);
    place(board, b_a1_loc, Color::Black, Bug::ANT);

    const u64 position_hash = board.full_hash();
    const Color side_to_move = board.current_color;
    const int just_moved_loc = board.just_moved_loc;
    const usize action_index = board.action_index;

    const Value score = evaluate_board(board, 0);
    CHECK(evaluate_board(board, 0) == score);
    CHECK(board.full_hash() == position_hash);
    CHECK(board.current_color == side_to_move);
    CHECK(board.just_moved_loc == just_moved_loc);
    CHECK(board.action_index == action_index);

    board.ply = static_cast<u16>(board.ply + 12u);
    CHECK(evaluate_board(board, 0) == score);
}
