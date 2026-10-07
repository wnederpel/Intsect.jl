#include "intsect/perft.hpp"

#include "intsect/board.hpp"
#include "intsect/game_string.hpp"
#include "intsect/move_generation.hpp"
#include "spdlog/spdlog.h"

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace intsect {

namespace {

[[maybe_unused]] std::string format_with_thousands_sep(usize value) {
    std::string digits = std::to_string(value);
    const int insert_from = static_cast<int>(digits.size()) - 3;
    for (int i = insert_from; i > 0; i -= 3) {
        digits.insert(static_cast<usize>(i), ".");
    }
    return digits;
}

struct PerftContext {
    std::vector<std::array<Action, VALID_BUFFER_SIZE>> action_buffers;

    explicit PerftContext(int max_depth) : action_buffers(static_cast<usize>(max_depth) + 1u) {}
};

usize perft_impl(Board& board, int depth, PerftContext& context) {
    if (depth <= 0) {
        return 1;
    }

    auto& action_buffer = context.action_buffers[static_cast<usize>(depth)];
    get_valid_actions_into(board, action_buffer);
    const usize action_count = board.action_index;

    if (depth == 1)
        return static_cast<usize>(action_count);

    usize total = 0;
    for (usize i = 0; i < action_count; ++i) {
        const Action& action = action_buffer[static_cast<usize>(i)];
        bool s = board.do_action(action);
        total += perft_impl(board, depth - 1, context);
        s &= board.undo();

        if (!s) {
            SPDLOG_WARN("Some action was invalid");
            return (usize)-1;
        }
    }
    return total;
}

} // namespace

// Pass by reference for efficiency and to follow standard minimax/perft pattern.
// The board state is modified in place (do_action), explored recursively, then restored (undo).
usize perft(Board& board, int depth) {
    if (depth <= 0)
        return 1;

    PerftContext context(depth);
    return perft_impl(board, depth, context);
}

void perft_with_output(Board& board, int depth) {
    if (depth <= 0)
        return;

    PerftContext context(depth);
    for (int i = 1; i <= depth; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const usize result = perft_impl(board, i, context);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const double seconds = std::chrono::duration<double>(elapsed).count();
        const double mega_nodes_per_second =
            (seconds > 0.0) ? static_cast<double>(result) / seconds / 1000000.0 : 0.0;
        [[maybe_unused]] const usize knps_rounded = static_cast<usize>(mega_nodes_per_second + 0.5);

        SPDLOG_INFO("perft({}) = {}\n    time = {} s, speed = {} MN/S", i,
                    format_with_thousands_sep(result), seconds,
                    format_with_thousands_sep(knps_rounded));
    }
}

void perft(int depth, std::string s) {
    Board board = parse_game_string(s);
    perft_with_output(board, depth);
}

} // namespace intsect
