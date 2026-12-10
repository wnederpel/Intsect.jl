#include "intsect/evaluate.hpp"

#include "intsect/move_generation.hpp"
#include "intsect/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace intsect {

[[nodiscard]] inline usize color_index(Color c) noexcept {
    return static_cast<usize>(static_cast<u8>(c) - 1u);
}

struct SideMobility {
    float score = 0.0F;
    int reachable_queen_exits = 0;
    int queen_escape_options = 0;
};

[[nodiscard]] bool is_neighbor(int a, int b) {
    for (int n : all_neighs(a)) {
        if (n == b) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] int deployed_piece_count(const Board& board) noexcept {
    int deployed = 0;
    for (int loc : board.tile_locs) {
        if (loc >= 0 || loc == UNDERGROUND)
            ++deployed;
    }
    return deployed;
}

[[nodiscard]] bool has_evaluation_placement(const Board& board, Color color) noexcept {
    const usize color_i = color_index(color);
    const bool queen_required = !board.queen_placed[color_i] && board.turn >= 4;
    for (u8 tile : board.placeable_tiles[color_i]) {
        if (tile == EMPTY_TILE)
            continue;
        const Bug bug = get_tile_bug(tile);
        if (queen_required ? bug == Bug::QUEEN : (board.queen_placed[color_i] ||
                                                   bug != Bug::QUEEN))
            return true;
    }
    return false;
}

[[nodiscard]] SideMobility side_mobility_features(Board& board, Color color,
                                                  int target_queen_loc) {
    SideMobility features{};
    HexSet destinations{};
    HexSet reachable_exits{};
    HexSet queen_escapes{};
    std::array<Action, VALID_BUFFER_SIZE> actions{};
    const usize original_action_index = board.action_index;
    const int original_just_moved_loc = board.just_moved_loc;
    const int queen_loc =
        color == Color::White ? board.queen_pos_white : board.queen_pos_black;
    const std::array<int, 6> target_neighbors =
        target_queen_loc >= 0 ? all_neighs(target_queen_loc) : std::array<int, 6>{};

    if (color != board.current_color)
        board.just_moved_loc = INVALID_LOC;

    const usize color_i = color_index(color);
    if (board.queen_placed[color_i]) {
        board.action_index = 0;
        ActionArraySink sink{board, actions};
        add_moves(board, board.ispinned, sink, color);

        for (usize i = 0; i < board.action_index; ++i) {
            const Action& action = actions[i];
            if (action.kind != ActionKind::MOVE && action.kind != ActionKind::CLIMB)
                continue;

            destinations.set(action.to);
            if (action.from == queen_loc)
                queen_escapes.set(action.to);

            if (target_queen_loc >= 0 &&
                board.get_tile_on_board(action.to) == EMPTY_TILE) {
                for (int exit_loc : target_neighbors) {
                    if (action.to == exit_loc) {
                        reachable_exits.set(exit_loc);
                        break;
                    }
                }
            }
        }
    }

    if (target_queen_loc >= 0 && has_evaluation_placement(board, color)) {
        for_placement_locs(board, color, [&](int placement_loc) {
            if (board.get_tile_on_board(placement_loc) != EMPTY_TILE)
                return;
            for (int exit_loc : target_neighbors) {
                if (placement_loc == exit_loc) {
                    reachable_exits.set(exit_loc);
                    break;
                }
            }
        });
    }

    board.action_index = original_action_index;
    board.just_moved_loc = original_just_moved_loc;

    features.score = static_cast<float>(std::min(destinations.count(), 16)) * 0.2F;
    features.reachable_queen_exits = reachable_exits.count();
    features.queen_escape_options = queen_escapes.count();
    return features;
}

[[nodiscard]] float evaluate_queen_safety(const Board& board, Color color, int queen_loc,
                                         int reachable_attack_exits, int queen_escape_options,
                                         int deployed_pieces) {
    if (queen_loc < 0) {
        return 0.0F;
    }

    const u8 queen_tile = board.get_tile_on_board(queen_loc);
    if (queen_tile == EMPTY_TILE) {
        return 0.0F;
    }
    float score = 0.0F;
    int free_spots = 0;
    for (int n : all_neighs(queen_loc)) {
        const u8 tile = board.get_tile_on_board(n);
        if (tile == EMPTY_TILE) {
            ++free_spots;
            score += 0.5F;
            continue;
        }

        if (get_tile_color(tile) != color) {
            score -= 3.0F;
            if (get_tile_height(tile) >= 2u) {
                score -= 10.0F;
            }
        }
    }

    const float phase = std::min(static_cast<float>(deployed_pieces) / 12.0F, 2.0F);
    const float attack_pressure =
        0.75F + phase + static_cast<float>(std::max(0, 4 - free_spots)) * 0.5F;
    score -= static_cast<float>(std::min(reachable_attack_exits, 3)) * attack_pressure;
    score += static_cast<float>(std::min(queen_escape_options, 3)) * 1.5F;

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

        const u8 tile = board.get_tile_on_board(loc);
        if (tile == EMPTY_TILE || get_tile_height(tile) < 2u) {
            continue;
        }

        const Color top_color = get_tile_color(tile);
        const int opp_queen_loc =
            (top_color == Color::White) ? board.queen_pos_black : board.queen_pos_white;
        const int own_queen_loc =
            (top_color == Color::White) ? board.queen_pos_white : board.queen_pos_black;

        float added = 0.0F;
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

[[nodiscard]] float pieces_in_hand_penalty(const Board& board, Color color,
                                           int deployed_pieces) {
    float penalty = 0.0F;
    const auto& placeable = board.placeable_tiles[color_index(color)];
    const float deployed = static_cast<float>(deployed_pieces);

    const u8 ant_tile = placeable[static_cast<usize>(Bug::ANT) - 1u];
    if (ant_tile != EMPTY_TILE) {
        const int in_hand = static_cast<int>(MAX_BUG_NUMS[static_cast<usize>(Bug::ANT) - 1u]) -
                            static_cast<int>(get_tile_bug_num(ant_tile)) + 1;
        const float ramp = std::min(deployed / 10.0F, 2.0F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.5F;
    }

    const u8 mosquito_tile = placeable[static_cast<usize>(Bug::MOSQUITO) - 1u];
    if (mosquito_tile != EMPTY_TILE) {
        const float ramp = std::min(deployed / 8.0F, 2.5F);
        penalty -= ramp * 0.5F;
    }

    const u8 pillbug_tile = placeable[static_cast<usize>(Bug::PILLBUG) - 1u];
    if (pillbug_tile != EMPTY_TILE) {
        const float ramp = std::min(deployed / 10.0F, 2.0F);
        penalty -= ramp * 0.4F;
    }

    const u8 beetle_tile = placeable[static_cast<usize>(Bug::BEETLE) - 1u];
    if (beetle_tile != EMPTY_TILE) {
        const int in_hand = static_cast<int>(MAX_BUG_NUMS[static_cast<usize>(Bug::BEETLE) - 1u]) -
                            static_cast<int>(get_tile_bug_num(beetle_tile)) + 1;
        const float ramp = std::clamp((deployed - 16.0F) / 10.0F, 0.0F, 1.5F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.4F;
    }
    return penalty;
}

Value evaluate_board(Board& board, usize search_depth) {
    if (board.gameover) {
        if (board.victor == board.current_color) {
            return CHECK_MATE - Value(std::min(search_depth, usize(50)));
        }
        if (board.victor == Color::Draw) {
            return 0;
        }
        return -CHECK_MATE + Value(std::min(search_depth, usize(50)));
    }

    float score = 0.0F;

    update_ispinned_general(board);

    const int deployed_pieces = deployed_piece_count(board);
    const SideMobility white_mobility =
        side_mobility_features(board, Color::White, board.queen_pos_black);
    const SideMobility black_mobility =
        side_mobility_features(board, Color::Black, board.queen_pos_white);

    const float queen_safety_factor =
        1.0F + std::clamp((static_cast<float>(deployed_pieces) - 6.0F) / 8.0F, 0.0F, 2.0F);
    score += evaluate_queen_safety(board, Color::White, board.queen_pos_white,
                                   black_mobility.reachable_queen_exits,
                                   white_mobility.queen_escape_options, deployed_pieces) *
             queen_safety_factor;
    score -= evaluate_queen_safety(board, Color::Black, board.queen_pos_black,
                                   white_mobility.reachable_queen_exits,
                                   black_mobility.queen_escape_options, deployed_pieces) *
             queen_safety_factor;

    score += top_of_hive_score(board);

    score += white_mobility.score;
    score -= black_mobility.score;

    score += pieces_in_hand_penalty(board, Color::White, deployed_pieces);
    score -= pieces_in_hand_penalty(board, Color::Black, deployed_pieces);

    if (board.current_color == Color::Black) {
        score *= -1.0F;
    }

    return static_cast<Value>(std::lround(score * 100));
}

} // namespace intsect
