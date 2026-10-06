
#include "intsect/search.hpp"

#include "intsect/action_debug_string.hpp"
#include "intsect/board.hpp"
#include "intsect/board_visualization.hpp"
#include "intsect/evaluate.hpp"
#include "intsect/move_generation.hpp"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <iostream>

namespace intsect {

Action get_best_action(Board& board, float time_limit_s) {
    return timed_iterative_deepening(board, time_limit_s);
}

Action timed_iterative_deepening(Board& board, float time_limit_s) {
    const float safe_time_limit_s = (time_limit_s > 0.0F) ? time_limit_s : 0.0F;
    return iterative_deepening(board, safe_time_limit_s);
}

struct ActionBuffers {
    std::vector<std::array<Action, VALID_BUFFER_SIZE>> action_buffers;

    explicit ActionBuffers(std::size_t max_depth) : action_buffers(max_depth + 1u) {}
};

struct MinimaxSharedData {
    std::chrono::steady_clock::time_point deadline;
    std::vector<std::array<Action, VALID_BUFFER_SIZE>> action_buffers;

    bool times_up = false;
};

struct MinimaxData {
    int depth_to_go;
    std::size_t search_depth;
    float alpha = -INFINITY;
    float beta = INFINITY;
};

struct MinimaxOutput {
    Action best_action;
    float best_score;
};

bool times_up(std::chrono::time_point<std::chrono::steady_clock> deadline) {
    return std::chrono::steady_clock::now() >= deadline;
}

MinimaxOutput minimax(Board& board, MinimaxData d, MinimaxSharedData& shared_data) {
    if (d.depth_to_go <= 0 || board.gameover) {
        return MinimaxOutput{Action(), evaluate_board(board)};
    }

    float score_this_lvl = -INFINITY;
    Action best_action_this_lvl = Action();
    auto& buffer = shared_data.action_buffers[d.search_depth];

    if (d.depth_to_go >= 0) {
        if (!shared_data.times_up && times_up(shared_data.deadline)) {
            // Stop after we have searched a single action
            shared_data.times_up = true;
        }
    }

    get_valid_actions_into(board, buffer);
    const std::size_t action_count = board.action_index;
    for (std::size_t action_i = 0; action_i < action_count; action_i++) {
        Action action = buffer[action_i];
        if (!board.do_action(action)) {
            std::cout << "err: unable to do action " << action_debug_string(action) << "\n";
            print_board_visual(board);
            continue;
        }

        MinimaxData new_data = d;
        new_data.alpha = -d.beta;
        new_data.beta = -d.alpha;
        new_data.depth_to_go -= 1;
        new_data.search_depth += 1;
        // multiply minimax return and switch alpha/beta around because minimax computes score for
        // the current player (and the current player just switched bc of do action)
        float new_score = -minimax(board, new_data, shared_data).best_score;

        if (!board.undo()) {
            shared_data.times_up = true;
            std::cout << "err: unable to undo action " << action_debug_string(action) << "\n";
            print_board_visual(board);
            break;
        }

        if (new_score >= score_this_lvl) {
            score_this_lvl = new_score;
            best_action_this_lvl = action;

            if (score_this_lvl > d.alpha) {
                d.alpha = score_this_lvl;
            }
        }

        if (d.beta <= score_this_lvl) {
            break;
        }
        if (shared_data.times_up) {
            break;
        }
    }
    return MinimaxOutput{best_action_this_lvl, score_this_lvl};
}

Action iterative_deepening(Board& board, float time_limit_s) {
    Action best_action = Action();
    float best_score = -INFINITY;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<float>(time_limit_s));

    MinimaxSharedData shared_data = MinimaxSharedData{
        .deadline = deadline,
        .action_buffers = std::vector<std::array<Action, VALID_BUFFER_SIZE>>(100),
    };
    for (int depth = 1; true; depth++) {
        std::cout << "iterative deepening with " << depth << "\n";
        MinimaxData data = MinimaxData{
            .depth_to_go = depth,
            .search_depth = 0u,
        };

        auto output = minimax(board, data, shared_data);

        best_action = output.best_action;
        best_score = output.best_score;

        if (shared_data.times_up or times_up(deadline)) {
            break;
        }
    }
    // TODO: Add some logging frameworks
    std::cout << "best score = " << best_score << "\n";
    std::cout << "time over limit "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - deadline).count()
              << "\n";
    std::cout
        << "thought for "
        << std::chrono::duration<double>(std::chrono::steady_clock::now() - deadline).count() +
               time_limit_s
        << "\n";
    std::cout << "best action = " << action_debug_string(best_action) << "\n";
    return best_action;
}

} // namespace intsect