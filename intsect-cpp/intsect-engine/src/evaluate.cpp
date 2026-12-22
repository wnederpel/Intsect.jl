#include "intsect/evaluate.hpp"

#include "intsect/move_generation.hpp"
#include "intsect/tile.hpp"
#include "intsect/types.hpp"

#include <algorithm>
#include <cmath>

namespace intsect {

[[nodiscard]] inline usize color_index(Color c) noexcept {
    return static_cast<usize>(static_cast<u8>(c) - 1u);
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

    const u8 queen_tile = board.get_tile_on_board(queen_loc);
    if (queen_tile == EMPTY_TILE) {
        return 0.0F;
    }

    int free_spots = 0;
    for (int n : all_neighs(queen_loc)) {
        if (board.get_tile_on_board(n) == EMPTY_TILE) {
            ++free_spots;
        }
    }

    // An empty neighbour is an escape square for the queen: good while she can move.
    // The weight grows late game (queen surround decides games at high ply).
    const float free_spot_weight =
        2.0F + std::clamp((static_cast<float>(board.ply) - 25.0F) / 15.0F, 0.0F, 2.0F);
    float score = free_spot_weight * static_cast<float>(free_spots);
    float pillbug_bonus = 20.0F;
    for (int n : all_neighs(queen_loc)) {
        const u8 tile = board.get_tile_on_board(n);
        if (tile == EMPTY_TILE) {
            continue;
        }

        if (get_tile_color(tile) == color) {
            const Bug bug = get_tile_bug(tile);
            // A pillbug/mosquito next to the own queen is only a real asset when the queen
            // is actually in danger (few free spots left); otherwise it is just a piece.
            // This removes a +20 cliff from quiet-looking placements next to the queen.
            if (bug == Bug::PILLBUG && free_spots <= 2) {
                score += pillbug_bonus;
                pillbug_bonus = 0.0F;
            }
            if (bug == Bug::MOSQUITO) {
                // this is beneficial only if the friendly pillbug is also there
                for (int n2 : all_neighs(n)) {
                    const u8 tile2 = board.get_tile_on_board(n2);
                    if (get_tile_bug(tile2) == Bug::PILLBUG &&
                        get_tile_color(tile) == board.current_color) {
                        score += pillbug_bonus;
                        pillbug_bonus = 0.0F;
                        break;
                    }
                }
            }
        } else {
            score -= 3.0F;
            if (get_tile_height(tile) >= 2u) {
                score -= 10.0F;
            }
        }
    }

    if (get_tile_bug(queen_tile) != Bug::QUEEN) {
        // Queen is covered and cannot use her free neighbours to escape: every free
        // neighbour is a hole the attacker can fill next. Saturate the penalty so a
        // single cover/uncover move cannot swing the eval by up to 5*6*queen_safety_factor.
        score -= 5.0F * static_cast<float>(std::min(free_spots, 3));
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
        const u8 max_num = MAX_BUG_NUMS[static_cast<usize>(bi)];

        for (u8 num = 0; num <= max_num; ++num) {
            const u8 tile_i = tile_from_info_as_index(color, bug, num);
            const int loc = board.tile_locs[static_cast<usize>(tile_i)];

            if (loc == NOT_PLACED || loc == INVALID_LOC || loc == UNDERGROUND) {
                continue;
            }

            const u8 tile = board.get_tile_on_board(loc);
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

    const u8 ant_tile = placeable[static_cast<usize>(Bug::ANT) - 1u];
    if (ant_tile != EMPTY_TILE) {
        const int in_hand = static_cast<int>(MAX_BUG_NUMS[static_cast<usize>(Bug::ANT) - 1u]) -
                            static_cast<int>(get_tile_bug_num(ant_tile)) + 1;
        const float ramp = std::min(ply / 10.0F, 2.0F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.5F;
    }

    const u8 mosquito_tile = placeable[static_cast<usize>(Bug::MOSQUITO) - 1u];
    if (mosquito_tile != EMPTY_TILE) {
        const float ramp = std::min(ply / 8.0F, 2.5F);
        penalty -= ramp * 0.5F;
    }

    const u8 pillbug_tile = placeable[static_cast<usize>(Bug::PILLBUG) - 1u];
    if (pillbug_tile != EMPTY_TILE) {
        const float ramp = std::min(ply / 10.0F, 2.0F);
        penalty -= ramp * 0.4F;
    }

    const u8 beetle_tile = placeable[static_cast<usize>(Bug::BEETLE) - 1u];
    if (beetle_tile != EMPTY_TILE) {
        const int in_hand = static_cast<int>(MAX_BUG_NUMS[static_cast<usize>(Bug::BEETLE) - 1u]) -
                            static_cast<int>(get_tile_bug_num(beetle_tile)) + 1;
        const float ramp = std::clamp((ply - 16.0F) / 10.0F, 0.0F, 1.5F);
        penalty -= static_cast<float>(in_hand) * ramp * 0.4F;
    }
    return penalty;
}

// Tempo/fillers: how many of the enemy queen's free (empty) neighbors are adjacent to at
// least one of our non-pinned pieces — i.e. spots we could fill next move to continue
// the surround. Cheap: at most 6 free spots x 6 neighbors = 36 tile lookups per queen.
[[nodiscard]] float queen_fillers(const Board& board, Color us, int enemy_queen_loc) {
    if (enemy_queen_loc < 0)
        return 0.0F;
    int fillers = 0;
    for (int spot : all_neighs(enemy_queen_loc)) {
        if (board.get_tile_on_board(spot) != EMPTY_TILE)
            continue;
        // Can any of our pieces reach this spot? Approximate: any adjacent non-pinned
        // friendly piece at ground level (height 1) can potentially move there.
        for (int n : all_neighs(spot)) {
            const u8 t = board.get_tile_on_board(n);
            if (t == EMPTY_TILE)
                continue;
            if (get_tile_color(t) != us)
                continue;
            if (board.ispinned.get(n))
                continue;
            if (get_tile_height(t) > 1u)
                continue; // on top of hive, can't slide to ground spot
            ++fillers;
            break;
        }
    }
    return static_cast<float>(fillers);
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

    // Queen tempo / fillers (Idea 4 from QUIESCENCE_SEARCH_REPORT.md):
    // how many of the enemy queen's free spots can we fill next move. Very low weight —
    // the approximation (any adjacent non-pinned piece) overestimates real mobility.
    const float ply = static_cast<float>(board.ply);
    const float tempo_ramp = std::clamp((ply - 40.0F) / 20.0F, 0.0F, 1.0F);
    if (tempo_ramp > 0.0F) {
        const float fillers_w = queen_fillers(board, Color::White, board.queen_pos_black);
        const float fillers_b = queen_fillers(board, Color::Black, board.queen_pos_white);
        score += 0.5F * tempo_ramp * (fillers_w - fillers_b);
    }

    if (board.current_color == Color::Black) {
        score *= -1.0F;
    }

    return static_cast<Value>(std::lround(score * 100));
}

} // namespace intsect
