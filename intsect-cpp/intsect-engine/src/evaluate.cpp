#include "intsect/evaluate.hpp"

#include "intsect/move_generation.hpp"
#include "intsect/types.hpp"

#include <algorithm>
#include <cmath>

namespace intsect {

namespace {

[[nodiscard]] inline std::size_t color_index(Color c) noexcept {
    return static_cast<std::size_t>(static_cast<uint8_t>(c) - 1u);
}

[[nodiscard]] float freedom_bug_score(Bug bug) {
    switch (bug) {
    case Bug::ANT:
        return 13.0F;
    case Bug::BEETLE:
        return 12.0F;
    case Bug::MOSQUITO:
        return 8.0F;
    case Bug::LADYBUG:
        return 6.0F;
    case Bug::QUEEN:
        return 2.5F;
    case Bug::PILLBUG:
        return 1.5F;
    case Bug::SPIDER:
    case Bug::GRASSHOPPER:
        return 0.5F;
    }
    return 0.0F;
}

[[nodiscard]] bool is_neighbor(int a, int b) {
    for (int n : all_neighs(a)) {
        if (n == b) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] float evaluate_queen_safety(const Board& board, Color color, int queen_loc) {
    if (queen_loc < 0) {
        return 0.0F;
    }

    const uint8_t queen_tile = board.get_tile_on_board(queen_loc);
    if (queen_tile == EMPTY_TILE) {
        return 0.0F;
    }

    float score = 0.0F;
    int free_spots = 0;
    float pillbug_bonus = 20.0F;
    for (int n : all_neighs(queen_loc)) {
        const uint8_t tile = board.get_tile_on_board(n);
        if (tile == EMPTY_TILE) {
            ++free_spots;
            score += 2.0F;
            continue;
        }

        if (get_tile_color(tile) == color) {
            const Bug bug = get_tile_bug(tile);
            if (bug == Bug::PILLBUG || bug == Bug::MOSQUITO) {
                score += pillbug_bonus;
                pillbug_bonus = 0.0F;
            }
        } else {
            score -= 3.0F;
            if (get_tile_height(tile) >= 2u) {
                score -= 10.0F;
            }
        }
    }

    if (get_tile_bug(queen_tile) != Bug::QUEEN) {
        score -= static_cast<float>(5 * free_spots);
    }

    return score;
}

[[nodiscard]] float top_of_hive_score(const Board& board) {
    float score = 0.0F;
    for (int loc : board.tile_locs) {
        if (loc < 0) {
            continue;
        }

        const uint8_t tile = board.get_tile_on_board(loc);
        if (tile == EMPTY_TILE || get_tile_height(tile) < 2u) {
            continue;
        }

        const Color top_color = get_tile_color(tile);
        const int opp_queen_loc =
            (top_color == Color::White) ? board.queen_pos_black : board.queen_pos_white;
        const int own_queen_loc =
            (top_color == Color::White) ? board.queen_pos_white : board.queen_pos_black;

        float added = 2.0F;
        if (opp_queen_loc >= 0 && is_neighbor(loc, opp_queen_loc)) {
            added += 8.0F;
        }
        if (own_queen_loc >= 0 && is_neighbor(loc, own_queen_loc)) {
            added += 2.0F;
        }

        if (top_color == Color::White) {
            score += added;
        } else {
            score -= added;
        }
    }
    return score;
}

[[nodiscard]] float piece_freedom_score(const Board& board, Color color) {
    float score = 0.0F;
    for (int bi = 0; bi < BUGS_IN_PLAY; ++bi) {
        const Bug bug = static_cast<Bug>(bi + 1);
        const uint8_t max_num = MAX_BUG_NUMS[static_cast<std::size_t>(bi)];

        for (uint8_t num = 0; num <= max_num; ++num) {
            const uint8_t tile_i = tile_from_info_as_index(color, bug, num);
            const int loc = board.tile_locs[static_cast<std::size_t>(tile_i)];

            if (loc == NOT_PLACED || loc == INVALID_LOC || loc == UNDERGROUND) {
                continue;
            }

            const uint8_t tile = board.get_tile_on_board(loc);
            if (tile == EMPTY_TILE || get_tile_height(tile) > 1u) {
                continue;
            }

            if (board.ispinned.get(loc)) {
                if (bug == Bug::BEETLE) {
                    score -= 3.0F;
                }
                continue;
            }

            score += freedom_bug_score(bug);
        }
    }
    return score;
}

[[nodiscard]] float pieces_in_hand_penalty(const Board& board, Color color) {
    float penalty = 0.0F;
    const auto& placeable = board.placeable_tiles[color_index(color)];
    const float ply = static_cast<float>(board.ply);

    const uint8_t ant_tile = placeable[static_cast<std::size_t>(Bug::ANT) - 1u];
    if (ant_tile != EMPTY_TILE) {
        const int in_hand =
            static_cast<int>(MAX_BUG_NUMS[static_cast<std::size_t>(Bug::ANT) - 1u]) -
            static_cast<int>(get_tile_bug_num(ant_tile)) + 1;
        const float ramp = std::min(ply / 10.0F, 2.0F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.5F;
    }

    const uint8_t mosquito_tile = placeable[static_cast<std::size_t>(Bug::MOSQUITO) - 1u];
    if (mosquito_tile != EMPTY_TILE) {
        const float ramp = std::min(ply / 8.0F, 2.5F);
        penalty -= ramp * 0.5F;
    }

    const uint8_t pillbug_tile = placeable[static_cast<std::size_t>(Bug::PILLBUG) - 1u];
    if (pillbug_tile != EMPTY_TILE) {
        const float ramp = std::min(ply / 10.0F, 2.0F);
        penalty -= ramp * 0.4F;
    }

    const uint8_t beetle_tile = placeable[static_cast<std::size_t>(Bug::BEETLE) - 1u];
    if (beetle_tile != EMPTY_TILE) {
        const int in_hand =
            static_cast<int>(MAX_BUG_NUMS[static_cast<std::size_t>(Bug::BEETLE) - 1u]) -
            static_cast<int>(get_tile_bug_num(beetle_tile)) + 1;
        const float ramp = std::clamp((ply - 16.0F) / 10.0F, 0.0F, 1.5F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.4F;
    }
    return penalty;
}

} // namespace

float evaluate_board(Board& board) {
    if (board.gameover) {
        if (board.victor == board.current_color) {
            return INFINITY;
        }
        if (board.victor == Color::Draw) {
            return 0.0F;
        }
        return -INFINITY;
    }

    float score = 0.0F;

    update_ispinned_general(board);

    const float queen_safety_factor =
        1.0F + std::clamp((static_cast<float>(board.ply) - 15.0F) / 10.0F, 0.0F, 2.0F);
    score +=
        evaluate_queen_safety(board, Color::White, board.queen_pos_white) * queen_safety_factor;
    score -=
        evaluate_queen_safety(board, Color::Black, board.queen_pos_black) * queen_safety_factor;

    score += top_of_hive_score(board);

    score += piece_freedom_score(board, Color::White) * 0.2F;
    score -= piece_freedom_score(board, Color::Black) * 0.2F;

    score += pieces_in_hand_penalty(board, Color::White);
    score -= pieces_in_hand_penalty(board, Color::Black);

    if (board.current_color == Color::Black) {
        score *= -1.0F;
    }

    return score;
}

} // namespace intsect
