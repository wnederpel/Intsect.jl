#include "intsect/board.hpp"
#include "intsect/game_string.hpp"
#include "intsect/move_generation.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace intsect;

namespace {

// Counts every piece on the board: top tiles plus underworld entries.
int count_pieces(const Board& board) {
    int n = 0;
    for (int l = 0; l < GRID_SIZE; ++l) {
        const usize idx = static_cast<usize>(l);
        if (board.get_tile_on_board(l) != EMPTY_TILE) {
            ++n;
        }
        for (usize i = 0; i < board.underworld_sizes[idx]; ++i) {
            if (board.underworld[idx][i] != EMPTY_TILE) {
                ++n;
            }
        }
    }
    return n;
}

// Invariants that must hold after every action, for every hex.
void check_stack_invariants(const Board& board, int loc, int expected_pieces) {
    const usize idx = static_cast<usize>(loc);
    const usize sizes = board.underworld_sizes[idx];
    INFO("loc ", loc, " underworld_sizes ", sizes);
    CHECK(sizes <= static_cast<usize>(MAX_UNDERWORLD_DEPTH));
    const u8 top = board.get_tile_on_board(loc);
    if (top == EMPTY_TILE) {
        CHECK(sizes == 0); // no orphaned underworld under an empty hex
    } else {
        // The 2-bit height field saturates on deep stacks (height caps at 4),
        // so exact equality is not required; what must hold is the functional
        // contract: ground pieces read as height 1 and stacked pieces as
        // height >= 2 (move generation and movestring parsing distinguish
        // MOVE from CLIMB on this).
        const u8 height = get_tile_height(top);
        if (sizes == 0) {
            CHECK(height == 1);
        } else {
            CHECK(height >= 2);
        }
    }
    CHECK(count_pieces(board) == expected_pieces);
}

} // namespace

// Diagnostic for owner-reported arenant errors (illegal moves, unparseable
// references, illegal pass): deep stacks on one hex. Builds the tallest
// stack the rules allow -- 1 base piece + 4 beetles + 2 mosquitoes = 7
// pieces (6 in the underworld, exactly MAX_UNDERWORLD_DEPTH) -- and verifies
// the do_climb bounds check rejects an 8th piece without touching the board.
// Ladybugs never land on occupied hexes (their step-3 targets are empty) and
// pillbug throws target empty hexes, so they cannot extend the stack.
TEST_CASE("Deep stacks keep board state consistent") {
    // Heap-allocated: Board is far too large for the stack.
    auto board_ptr = std::make_unique<Board>();
    Board& board = *board_ptr;
    const int stack = MID;
    const int staging = apply_direction(MID, Direction::E);

    struct Piece {
        Color color;
        Bug bug;
        u8 num;
    };
    // The maximum stack: base piece plus every piece that can end a move on
    // an occupied hex (4 beetles + 2 mosquitoes). Colors alternate with
    // passes so turns stay sane.
    const Piece pieces[] = {
        {Color::White, Bug::QUEEN, 0},    // base
        {Color::Black, Bug::BEETLE, 0},   // bB1
        {Color::White, Bug::BEETLE, 0},   // wB1
        {Color::Black, Bug::BEETLE, 1},   // bB2
        {Color::White, Bug::BEETLE, 1},   // wB2
        {Color::Black, Bug::MOSQUITO, 0}, // bM
        {Color::White, Bug::MOSQUITO, 0}, // wM
    };
    constexpr int num_pieces = static_cast<int>(sizeof(pieces) / sizeof(pieces[0]));
    static_assert(num_pieces - 1 == MAX_UNDERWORLD_DEPTH,
                  "test stack must exactly fill the underworld");

    int placed = 0;
    for (int i = 0; i < num_pieces; ++i) {
        const u8 tile = tile_from_info(pieces[i].color, pieces[i].bug, pieces[i].num);
        if (i == 0) {
            REQUIRE(board.do_action(Action::make_placement(stack, tile)));
        } else {
            // Stage the piece next to the stack, then climb it on top.
            REQUIRE(board.do_action(Action::make_placement(staging, tile)));
            REQUIRE(board.do_action(Action::make_climb(staging, stack)));
        }
        ++placed; // one new piece per iteration (staging + climb is the same piece)
        // Keep turns alternating: after each white action black passes, etc.
        // (do_action flips color; placement/climb don't check color, passes just
        // flip it back when needed.)
        if (board.current_color == pieces[i].color) {
            REQUIRE(board.do_action(Action::make_pass()));
        }
        check_stack_invariants(board, stack, placed);
    }

    // Boundary: one more climb onto the full stack must be rejected by the
    // do_climb bounds check, leaving the board completely unharmed.
    {
        const u8 extra = tile_from_info(Color::Black, Bug::LADYBUG, 0);
        REQUIRE(board.do_action(Action::make_placement(staging, extra)));
        ++placed;
        const u8 top_before = board.get_tile_on_board(stack);
        const auto sizes_before = board.underworld_sizes;
        CHECK_FALSE(board.do_action(Action::make_climb(staging, stack)));
        CHECK(board.get_tile_on_board(stack) == top_before);
        CHECK(board.underworld_sizes == sizes_before);
        check_stack_invariants(board, stack, placed);
        // Retract the staging placement so the rest of the test sees the
        // plain max stack again.
        REQUIRE(board.undo());
        --placed;
    }

    // The top piece moves off the deep stack; the release must restore a
    // consistent height for the new top.
    const int goal = apply_direction(stack, Direction::W);
    REQUIRE(board.get_tile_on_board(goal) == EMPTY_TILE);
    REQUIRE(board.do_action(Action::make_climb(stack, goal)));
    check_stack_invariants(board, stack, placed);
    check_stack_invariants(board, goal, placed);

    // Every remaining valid action must round-trip through movestrings.
    const std::vector<Action> actions = get_valid_actions(board);
    for (const Action& a : actions) {
        const std::string s = move_string_from_action(board, a);
        const auto parsed = action_from_move_string(board, s);
        INFO("movestring '", s, "'");
        REQUIRE(parsed.has_value());
        CHECK(*parsed == a);
    }
}
