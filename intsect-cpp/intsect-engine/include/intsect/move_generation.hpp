#pragma once

#include "board.hpp"

#include <array>
#include <bit>
#include <vector>

namespace intsect {

inline constexpr int MAX_SEARCH_DEPTH = 100;
inline constexpr int VALID_BUFFER_SIZE = 400;
inline constexpr std::array<u8, BUGS_IN_PLAY> MAX_NUMS = {2, 2, 1, 1, 0, 0, 0, 0};

inline constexpr std::array<Direction, 6> JULIA_NEIGH_ORDER = {
    Direction::E, Direction::SE, Direction::SW, Direction::W, Direction::NW, Direction::NE};

inline constexpr std::array<Direction, 6> MOVEGEN_DIRECTION_ORDER = {
    Direction::NW, Direction::NE, Direction::E, Direction::SE, Direction::SW, Direction::W};

struct ActionArraySink {
    Board& board;
    std::array<Action, VALID_BUFFER_SIZE>& actions;

    void push_back(Action action) {
        actions[static_cast<usize>(board.action_index)] = action;
        ++board.action_index;
    }

    [[nodiscard]] bool empty() const noexcept {
        return board.action_index == 0;
    }
};

inline std::array<int, 6> all_neighs(int loc) noexcept {
    return {apply_direction(loc, Direction::E),  apply_direction(loc, Direction::SE),
            apply_direction(loc, Direction::SW), apply_direction(loc, Direction::W),
            apply_direction(loc, Direction::NW), apply_direction(loc, Direction::NE)};
}

[[nodiscard]] inline bool can_slide(int i, const Board& board,
                                    const std::array<int, 6>& neigh_locs) noexcept {
    const int left_i = (i == 0) ? 5 : i - 1;
    const int right_i = (i == 5) ? 0 : i + 1;

    const int left_neigh = neigh_locs[static_cast<usize>(left_i)];
    const int right_neigh = neigh_locs[static_cast<usize>(right_i)];
    const int goal = neigh_locs[static_cast<usize>(i)];

    const bool goal_empty = board.get_tile_on_board(goal) == EMPTY_TILE;
    const bool left_empty = board.get_tile_on_board(left_neigh) == EMPTY_TILE;
    const bool right_empty = board.get_tile_on_board(right_neigh) == EMPTY_TILE;
    return goal_empty && (left_empty != right_empty);
}

[[nodiscard]] inline u8 get_slide_neighs(const Board& board,
                                         const std::array<int, 6>& all_neighbors) noexcept {
    // perf: possible target for micro optimization
    int occupied = 0;
    for (int i = 5; i >= 0; --i) {
        occupied <<= 1;
        if (board.get_tile_on_board(all_neighbors[static_cast<usize>(i)]) != EMPTY_TILE) {
            occupied |= 1;
            occupied |= 1 << 6;
            occupied |= 1 << 12;
        }
    }

    const int slidable = ((~occupied & ((occupied << 1) ^ (occupied >> 1))) >> 6) & 0x3f;
    return static_cast<u8>(slidable);
}

inline void move_1(const Board& board, int startloc, HexSet& move_to_set) {
    const std::array<int, 6> neigh_locs = all_neighs(startloc);
    u8 slide_neighs = get_slide_neighs(board, neigh_locs);

    while (slide_neighs != 0) {
        const u8 bit_i = static_cast<u8>(std::countr_zero(slide_neighs));
        slide_neighs = static_cast<u8>(slide_neighs & static_cast<u8>(slide_neighs - 1));
        move_to_set.set(neigh_locs[bit_i]);
    }
}

inline void queen_moves(const Board& board, int startloc, HexSet& move_to_set) {
    move_1(board, startloc, move_to_set);
}

inline void grasshopper_moves(const Board& board, int startloc, HexSet& move_to_set) {
    for (Direction dir : MOVEGEN_DIRECTION_ORDER) {
        if (board.get_tile_on_board(apply_direction(startloc, dir)) == EMPTY_TILE)
            continue;

        int loc = startloc;
        while (true) {
            loc = apply_direction(loc, dir);
            if (board.get_tile_on_board(loc) == EMPTY_TILE)
                break;
        }
        move_to_set.set(loc);
    }
}

inline void update_ispinned_general(Board& board) {
    // perf: potential target for micro optimization
    board.ispinned.clear();

    PinnedStoreEntry& pinned_entry =
        board.pinned_store[static_cast<usize>(board.location_hash & PINNED_STORE_MASK)];
    if (pinned_entry.location_hash == board.location_hash) {
        board.ispinned.union_with(pinned_entry.pinned_pieces_hs);
        return;
    }

    HexSet& visited = board.workspaces.ispinned_visited;
    visited.clear();

    std::array<int, GRID_SIZE>& depth_dict = board.workspaces.depth_dict;
    std::array<int, GRID_SIZE>& low_dict = board.workspaces.low_dict;
    std::array<int, GRID_SIZE>& parent_dict = board.workspaces.parent_dict;
    parent_dict.fill(INVALID_LOC);

    int start_loc = MID;
    if (board.queen_pos_white >= 0)
        start_loc = board.queen_pos_white;
    else if (board.queen_pos_black >= 0)
        start_loc = board.queen_pos_black;

    struct Rec {
        static void run(Board& b, HexSet& vis, std::array<int, GRID_SIZE>& depth,
                        std::array<int, GRID_SIZE>& low, std::array<int, GRID_SIZE>& parent,
                        int loc, int d) {
            vis.set(loc);
            depth[static_cast<usize>(loc)] = d;
            low[static_cast<usize>(loc)] = d;

            int child_count = 0;
            bool is_articulation = false;
            const auto neighbors = all_neighs(loc);
            for (int nloc : neighbors) {
                if (b.get_tile_on_board(nloc) == EMPTY_TILE)
                    continue;

                if (!vis.get(nloc)) {
                    parent[static_cast<usize>(nloc)] = loc;
                    run(b, vis, depth, low, parent, nloc, d + 1);
                    ++child_count;
                    if (low[static_cast<usize>(nloc)] >= depth[static_cast<usize>(loc)])
                        is_articulation = true;
                    low[static_cast<usize>(loc)] =
                        std::min(low[static_cast<usize>(loc)], low[static_cast<usize>(nloc)]);
                } else if (nloc != parent[static_cast<usize>(loc)]) {
                    low[static_cast<usize>(loc)] =
                        std::min(low[static_cast<usize>(loc)], depth[static_cast<usize>(nloc)]);
                }
            }

            if ((parent[static_cast<usize>(loc)] != INVALID_LOC && is_articulation) ||
                (parent[static_cast<usize>(loc)] == INVALID_LOC && child_count > 1)) {
                b.ispinned.set(loc);
            }
        }
    };

    Rec::run(board, visited, depth_dict, low_dict, parent_dict, start_loc, 0);

    pinned_entry.location_hash = board.location_hash;
    pinned_entry.pinned_pieces_hs.clear();
    pinned_entry.pinned_pieces_hs.union_with(board.ispinned);
}

inline void ant_moves(Board& board, int startloc, HexSet& move_to_set) {
    const u8 tmp_tile = board.get_tile_on_board(startloc);
    const u64 move_entry_hash = board.location_hash ^ detail::location_hash_value(startloc);

    MoveStoreEntry& move_entry =
        board.move_store[static_cast<usize>(move_entry_hash & MOVE_STORE_MASK)];
    if (move_entry.location_hash == move_entry_hash && move_entry.ant_reachable_hs.get(startloc)) {
        move_to_set.union_with(move_entry.ant_reachable_hs);
        move_to_set.remove(startloc);
        return;
    }

    board.set_tile_on_board(startloc, EMPTY_TILE);

    std::array<int, GRID_SIZE>& stack_arr = board.workspaces.ant_stack;
    int stack_ptr = 1;
    stack_arr[0] = startloc;
    move_to_set.set(startloc);

    while (stack_ptr != 0) {
        const int loc = stack_arr[static_cast<usize>(stack_ptr - 1)];
        --stack_ptr;

        const std::array<int, 6> neigh_locs = all_neighs(loc);
        u8 slide_neighs = get_slide_neighs(board, neigh_locs);

        while (slide_neighs != 0) {
            const u8 bit_i = static_cast<u8>(std::countr_zero(slide_neighs));
            slide_neighs = static_cast<u8>(slide_neighs & static_cast<u8>(slide_neighs - 1));

            const int neigh_loc = neigh_locs[bit_i];
            if (!move_to_set.get(neigh_loc)) {
                move_to_set.set(neigh_loc);
                stack_arr[static_cast<usize>(stack_ptr)] = neigh_loc;
                ++stack_ptr;
            }
        }
    }

    board.set_tile_on_board(startloc, tmp_tile);

    if (move_entry.location_hash != move_entry_hash && move_to_set.count() > 10) {
        move_entry.location_hash = move_entry_hash;
        move_entry.ant_reachable_hs.clear();
        move_entry.ant_reachable_hs.union_with(move_to_set);
    }

    move_to_set.remove(startloc);
}

inline void moves_to_depth(Board& board, int startloc, int depth, HexSet& move_to_set, int cur_loc,
                           int prev_loc) {
    // perf: potential target for caching
    if (depth == 0) {
        if (cur_loc != startloc)
            move_to_set.set(cur_loc);
        return;
    }

    const std::array<int, 6> neigh_locs = all_neighs(cur_loc);
    u8 slide_neighs = get_slide_neighs(board, neigh_locs);
    while (slide_neighs != 0) {
        const u8 bit_i = static_cast<u8>(std::countr_zero(slide_neighs));
        slide_neighs = static_cast<u8>(slide_neighs & static_cast<u8>(slide_neighs - 1));

        const int next_loc = neigh_locs[bit_i];
        if (next_loc == prev_loc)
            continue;
        moves_to_depth(board, startloc, depth - 1, move_to_set, next_loc, cur_loc);
    }
}

inline void move_3(Board& board, int startloc, HexSet& move_to_set) {
    const u8 tmp_tile = board.get_tile_on_board(startloc);
    board.set_tile_on_board(startloc, EMPTY_TILE);
    moves_to_depth(board, startloc, 3, move_to_set, startloc, INVALID_LOC);
    board.set_tile_on_board(startloc, tmp_tile);
}

inline void spider_moves(Board& board, int startloc, HexSet& move_to_set) {
    move_3(board, startloc, move_to_set);
}

[[nodiscard]] inline bool can_slide_pillbug(int i, const Board& board,
                                            const std::array<int, 6>& neigh_locs) {
    const int left_i = (i == 0) ? 5 : i - 1;
    const int right_i = (i == 5) ? 0 : i + 1;
    const u8 left_tile = board.get_tile_on_board(neigh_locs[static_cast<usize>(left_i)]);
    const u8 right_tile = board.get_tile_on_board(neigh_locs[static_cast<usize>(right_i)]);
    return get_tile_height(left_tile) < 2 || get_tile_height(right_tile) < 2;
}

[[nodiscard]] inline bool can_slide_high(int i, const Board& board,
                                         const std::array<int, 6>& neigh_locs, u8 height) {
    const int left_i = (i == 0) ? 5 : i - 1;
    const int right_i = (i == 5) ? 0 : i + 1;

    const u8 left_tile = board.get_tile_on_board(neigh_locs[static_cast<usize>(left_i)]);
    const u8 right_tile = board.get_tile_on_board(neigh_locs[static_cast<usize>(right_i)]);
    const u8 goal_tile = board.get_tile_on_board(neigh_locs[static_cast<usize>(i)]);

    const u8 left_h = get_tile_height(left_tile);
    const u8 right_h = get_tile_height(right_tile);
    const u8 goal_h = get_tile_height(goal_tile);
    const u8 needed = static_cast<u8>(std::max<int>(goal_h + 1, height));

    return left_h < needed || right_h < needed;
}

inline void beetle_moves(Board& board, int startloc, u8 height, HexSet& move_to_set) {
    const std::array<int, 6> neigh_locs = all_neighs(startloc);
    if (height != 1) {
        for (int i = 0; i < 6; ++i) {
            if (can_slide_high(i, board, neigh_locs, height))
                move_to_set.set(neigh_locs[static_cast<usize>(i)]);
        }
        return;
    }

    const u8 tmp_tile = board.get_tile_on_board(startloc);
    board.set_tile_on_board(startloc, EMPTY_TILE);

    for (int i = 0; i < 6; ++i) {
        const int goal_loc = neigh_locs[static_cast<usize>(i)];
        const bool occupied = board.get_tile_on_board(goal_loc) != EMPTY_TILE;
        if ((occupied && can_slide_high(i, board, neigh_locs, 1)) ||
            (!occupied && can_slide(i, board, neigh_locs))) {
            move_to_set.set(goal_loc);
        }
    }

    board.set_tile_on_board(startloc, tmp_tile);
}

inline void ladybug_moves(Board& board, int startloc, HexSet& move_to_set) {
    // perf: potential target for caching (note that we'd need a location + height cache, although
    // this is far from the full hash, using the full hash might work wel enough)
    const u8 tmp_tile = board.get_tile_on_board(startloc);
    board.set_tile_on_board(startloc, EMPTY_TILE);

    HexSet& visited_step_2 = board.workspaces.ladybug_visited_step_2;
    visited_step_2.clear();

    const std::array<int, 6> neigh_locs = all_neighs(startloc);

    for (int i = 0; i < 6; ++i) {
        const int step_1_loc = neigh_locs[static_cast<usize>(i)];
        const u8 step_1_tile = board.get_tile_on_board(step_1_loc);
        if (step_1_tile == EMPTY_TILE)
            continue;

        const int step_1_left_i = (i == 0) ? 5 : i - 1;
        const int step_1_right_i = (i == 5) ? 0 : i + 1;
        const u8 step_1_left_tile =
            board.get_tile_on_board(neigh_locs[static_cast<usize>(step_1_left_i)]);
        const u8 step_1_right_tile =
            board.get_tile_on_board(neigh_locs[static_cast<usize>(step_1_right_i)]);

        const u8 step_1_height_raw = static_cast<u8>(step_1_tile & 0x03u);
        const u8 step_1_left_h =
            step_1_left_tile == EMPTY_TILE ? 0 : static_cast<u8>((step_1_left_tile & 0x03u) + 1);
        const u8 step_1_right_h =
            step_1_right_tile == EMPTY_TILE ? 0 : static_cast<u8>((step_1_right_tile & 0x03u) + 1);
        const u8 step_1_height = static_cast<u8>(step_1_height_raw + 1);
        const u8 max_height_1 = static_cast<u8>(step_1_height + 1);

        if (!(step_1_left_h < max_height_1 || step_1_right_h < max_height_1))
            continue;

        const std::array<int, 6> step_2_locs = all_neighs(step_1_loc);
        for (int j = 0; j < 6; ++j) {
            const int step_2_loc = step_2_locs[static_cast<usize>(j)];
            const u8 step_2_tile = board.get_tile_on_board(step_2_loc);
            if (step_2_tile == EMPTY_TILE || visited_step_2.get(step_2_loc))
                continue;

            const int step_2_left_i = (j == 0) ? 5 : j - 1;
            const int step_2_right_i = (j == 5) ? 0 : j + 1;
            const u8 step_2_left_tile =
                board.get_tile_on_board(step_2_locs[static_cast<usize>(step_2_left_i)]);
            const u8 step_2_right_tile =
                board.get_tile_on_board(step_2_locs[static_cast<usize>(step_2_right_i)]);

            const u8 step_2_height_raw = static_cast<u8>(step_2_tile & 0x03u);
            const u8 step_2_left_h = step_2_left_tile == EMPTY_TILE
                                         ? 0
                                         : static_cast<u8>((step_2_left_tile & 0x03u) + 1);
            const u8 step_2_right_h = step_2_right_tile == EMPTY_TILE
                                          ? 0
                                          : static_cast<u8>((step_2_right_tile & 0x03u) + 1);
            const u8 step_2_height = static_cast<u8>(step_2_height_raw + 1);
            const u8 h_1_to_2 = static_cast<u8>(step_1_height + 1);
            const u8 max_height_2 = static_cast<u8>(std::max<int>(step_2_height + 1, h_1_to_2));

            if (!(step_2_left_h < max_height_2 || step_2_right_h < max_height_2))
                continue;

            visited_step_2.set(step_2_loc);

            const std::array<int, 6> step_3_locs = all_neighs(step_2_loc);
            for (int k = 0; k < 6; ++k) {
                const int step_3_loc = step_3_locs[static_cast<usize>(k)];
                if (board.get_tile_on_board(step_3_loc) != EMPTY_TILE ||
                    move_to_set.get(step_3_loc))
                    continue;

                const int step_3_left_i = (k == 0) ? 5 : k - 1;
                const int step_3_right_i = (k == 5) ? 0 : k + 1;
                const u8 step_3_left_tile =
                    board.get_tile_on_board(step_3_locs[static_cast<usize>(step_3_left_i)]);
                const u8 step_3_right_tile =
                    board.get_tile_on_board(step_3_locs[static_cast<usize>(step_3_right_i)]);

                const u8 step_3_left_h = step_3_left_tile == EMPTY_TILE
                                             ? 0
                                             : static_cast<u8>((step_3_left_tile & 0x03u) + 1);
                const u8 step_3_right_h = step_3_right_tile == EMPTY_TILE
                                              ? 0
                                              : static_cast<u8>((step_3_right_tile & 0x03u) + 1);
                const u8 max_height_3 = static_cast<u8>(step_2_height + 1);

                if (step_3_left_h < max_height_3 || step_3_right_h < max_height_3)
                    move_to_set.set(step_3_loc);
            }
        }
    }

    move_to_set.remove(startloc);
    board.set_tile_on_board(startloc, tmp_tile);
}

inline void pillbug_moves_normal(const Board& board, int startloc, const HexSet& ispinned,
                                 HexSet& move_to_set) {
    if (!ispinned.get(startloc))
        move_1(board, startloc, move_to_set);
}

inline void pillbug_moves_throw(const Board& board, int startloc, const HexSet& ispinned,
                                HexSet& from_locs_hs, HexSet& to_locs_hs) {
    const std::array<int, 6> neigh_locs = all_neighs(startloc);

    for (int i = 0; i < 6; ++i) {
        if (can_slide_pillbug(i, board, neigh_locs)) {
            const int loc = neigh_locs[static_cast<usize>(i)];
            if (board.get_tile_on_board(loc) == EMPTY_TILE)
                to_locs_hs.set(loc);
        }
    }

    for (int i = 0; i < 6; ++i) {
        const int loc = neigh_locs[static_cast<usize>(i)];
        const u8 tile = board.get_tile_on_board(loc);
        if (tile != EMPTY_TILE && !ispinned.get(loc) && loc != board.just_moved_loc &&
            get_tile_height(tile) == 1 && can_slide_pillbug(i, board, neigh_locs)) {
            from_locs_hs.set(loc);
        }
    }
}

inline void mosquito_moves(Board& board, int loc, u8 height, const HexSet& ispinned,
                           HexSet& move_to_set) {
    if (height > 1) {
        beetle_moves(board, loc, height, move_to_set);
        return;
    }

    if (ispinned.get(loc))
        return;

    int bugs_touched = 0;
    for (int neigh : all_neighs(loc)) {
        const u8 tile = board.get_tile_on_board(neigh);
        if (tile == EMPTY_TILE)
            continue;
        const int bug = static_cast<int>(get_tile_bug(tile));
        bugs_touched |= 1 << bug;
    }

    if ((bugs_touched & (1 << static_cast<int>(Bug::ANT))) != 0) {
        ant_moves(board, loc, move_to_set);
    } else {
        const int queen_or_pillbug =
            (1 << static_cast<int>(Bug::QUEEN)) | (1 << static_cast<int>(Bug::PILLBUG));
        if ((bugs_touched & queen_or_pillbug) != 0)
            queen_moves(board, loc, move_to_set);
        if ((bugs_touched & (1 << static_cast<int>(Bug::SPIDER))) != 0)
            spider_moves(board, loc, move_to_set);
    }

    if ((bugs_touched & (1 << static_cast<int>(Bug::GRASSHOPPER))) != 0)
        grasshopper_moves(board, loc, move_to_set);
    if ((bugs_touched & (1 << static_cast<int>(Bug::LADYBUG))) != 0)
        ladybug_moves(board, loc, move_to_set);
    if ((bugs_touched & (1 << static_cast<int>(Bug::BEETLE))) != 0)
        beetle_moves(board, loc, height, move_to_set);
}

inline void bugmoves(Board& board, int loc, int bug, u8 height, const HexSet& ispinned,
                     HexSet& move_to_set) {
    if (bug == static_cast<int>(Bug::BEETLE) && (!ispinned.get(loc) || height != 1)) {
        beetle_moves(board, loc, height, move_to_set);
    } else if (bug == static_cast<int>(Bug::MOSQUITO) && (!ispinned.get(loc) || height != 1)) {
        mosquito_moves(board, loc, height, ispinned, move_to_set);
    } else if (!ispinned.get(loc)) {
        if (bug == static_cast<int>(Bug::PILLBUG))
            pillbug_moves_normal(board, loc, ispinned, move_to_set);
        else if (bug == static_cast<int>(Bug::ANT))
            ant_moves(board, loc, move_to_set);
        else if (bug == static_cast<int>(Bug::SPIDER))
            spider_moves(board, loc, move_to_set);
        else if (bug == static_cast<int>(Bug::QUEEN))
            queen_moves(board, loc, move_to_set);
        else if (bug == static_cast<int>(Bug::GRASSHOPPER))
            grasshopper_moves(board, loc, move_to_set);
        else if (bug == static_cast<int>(Bug::LADYBUG))
            ladybug_moves(board, loc, move_to_set);
    }
}

[[nodiscard]] inline int count_occupied_neighs(const Board& board, int loc) noexcept {
    int count = 0;
    for (int neigh : all_neighs(loc)) {
        if (board.get_tile_on_board(neigh) != EMPTY_TILE)
            ++count;
    }
    return count;
}

// True when moving from_loc -> goal_loc leaves an enemy ant, queen, mosquito or beetle
// pinned (an articulation point of the hive graph after the move, and not pinned before).
[[nodiscard]] inline bool move_pins_enemy_piece(Board& board, const HexSet& ispinned, int from_loc,
                                                int goal_loc, Color current_color) {
    // A climb keeps the set of occupied tiles unchanged, so it cannot create a new pin.
    if (board.get_tile_on_board(goal_loc) != EMPTY_TILE)
        return false;

    int start_loc = MID;
    if (board.queen_pos_white >= 0)
        start_loc = board.queen_pos_white;
    else if (board.queen_pos_black >= 0)
        start_loc = board.queen_pos_black;
    else
        return false;

    HexSet& visited = board.workspaces.ispinned_visited;
    visited.clear();
    std::array<int, GRID_SIZE>& depth_dict = board.workspaces.depth_dict;
    std::array<int, GRID_SIZE>& low_dict = board.workspaces.low_dict;
    std::array<int, GRID_SIZE>& parent_dict = board.workspaces.parent_dict;
    parent_dict.fill(INVALID_LOC);

    HexSet pinned_after{};
    const Color enemy = other_color(current_color);

    struct Rec {
        static void run(const Board& b, int from_loc, int goal_loc, HexSet& vis,
                        std::array<int, GRID_SIZE>& depth, std::array<int, GRID_SIZE>& low,
                        std::array<int, GRID_SIZE>& parent, HexSet& pinned, int loc, int d) {
            const auto occupied = [&](int n) noexcept {
                if (n == from_loc)
                    return false;
                if (n == goal_loc)
                    return true;
                return b.get_tile_on_board(n) != EMPTY_TILE;
            };

            vis.set(loc);
            depth[static_cast<usize>(loc)] = d;
            low[static_cast<usize>(loc)] = d;

            int child_count = 0;
            bool is_articulation = false;
            const auto neighbors = all_neighs(loc);
            for (int nloc : neighbors) {
                if (!occupied(nloc))
                    continue;

                if (!vis.get(nloc)) {
                    parent[static_cast<usize>(nloc)] = loc;
                    run(b, from_loc, goal_loc, vis, depth, low, parent, pinned, nloc, d + 1);
                    ++child_count;
                    if (low[static_cast<usize>(nloc)] >= depth[static_cast<usize>(loc)])
                        is_articulation = true;
                    low[static_cast<usize>(loc)] =
                        std::min(low[static_cast<usize>(loc)], low[static_cast<usize>(nloc)]);
                } else if (nloc != parent[static_cast<usize>(loc)]) {
                    low[static_cast<usize>(loc)] =
                        std::min(low[static_cast<usize>(loc)], depth[static_cast<usize>(nloc)]);
                }
            }

            if ((parent[static_cast<usize>(loc)] != INVALID_LOC && is_articulation) ||
                (parent[static_cast<usize>(loc)] == INVALID_LOC && child_count > 1)) {
                pinned.set(loc);
            }
        }
    };

    Rec::run(board, from_loc, goal_loc, visited, depth_dict, low_dict, parent_dict, pinned_after,
             start_loc, 0);

    bool pins_enemy_piece = false;
    pinned_after.for_each_bit_set([&](int pinned_loc) {
        if (pins_enemy_piece || pinned_loc == goal_loc || ispinned.get(pinned_loc))
            return;
        const u8 tile = board.get_tile_on_board(pinned_loc);
        if (get_tile_color(tile) != enemy)
            return;
        const Bug bug = get_tile_bug(tile);
        if (bug == Bug::ANT || bug == Bug::QUEEN || bug == Bug::MOSQUITO || bug == Bug::BEETLE)
            pins_enemy_piece = true;
    });
    return pins_enemy_piece;
}

// Quiescence filter: a move is "noisy" (worth searching at a qsearch leaf) when it
//   - climbs onto the enemy queen's stack (located via queen_pos_*, so also when
//     she is covered and not the top tile),
//   - newly adds a 5th+ tile around the enemy queen (a ground-level shuffle between
//     two queen-adjacent spots changes nothing; a descent off a stack does add a
//     tile, because the origin stack remains occupied),
//   - newly pins an enemy ant, queen, mosquito or beetle (the origin must not
//     already hold the same single-enemy-AQMB configuration; a piece on top of a
//     stack can never pin, so the origin check only applies at height 1), or
//   - moves our own queen from a semi-surrounded spot (>= 5 occupied neighs) to a
//     less surrounded one (<= 3).
//
// Height aware: the mover is always the top tile of its origin stack. At height 1
// the origin becomes empty after the move; at height >= 2 (descending off a stack)
// the origin stays occupied, which affects both the goal's neighbor count and the
// surround count around the queen.
[[nodiscard]] inline bool is_noisy_move(Board& board, int from_loc, int goal_loc,
                                        Color current_color) {
    const u8 goal_tile = board.get_tile_on_board(goal_loc);
    const u8 from_tile = board.get_tile_on_board(from_loc);
    const int from_height = get_tile_height(from_tile);
    const Color enemy = other_color(current_color);
    // Actual loc of the enemy queen, valid even when she is covered (not the top
    // tile of her stack): check_gameover keeps queen_pos_* up to date on every
    // do/undo, falling back to the stored loc while she is underground.
    const int enemy_queen_loc =
        (current_color == Color::White) ? board.queen_pos_black : board.queen_pos_white;

    // Climb onto the enemy queen's stack. Compare locations, not top tiles: she is
    // still on that loc when another piece covers her.
    if (goal_loc == enemy_queen_loc)
        return true;
    if (goal_tile != EMPTY_TILE && get_tile_bug(goal_tile) == Bug::QUEEN &&
        get_tile_color(goal_tile) == enemy)
        return true; // fallback in case queen_pos is ever stale

    if (goal_tile == EMPTY_TILE) {
        if (enemy_queen_loc >= 0) {
            bool goal_touches_queen = false;
            bool from_touches_queen = false;
            int queen_occupied_neighs = 0;
            for (int neigh : all_neighs(enemy_queen_loc)) {
                if (neigh == goal_loc)
                    goal_touches_queen = true;
                if (neigh == from_loc)
                    from_touches_queen = true;
                if (board.get_tile_on_board(neigh) != EMPTY_TILE)
                    ++queen_occupied_neighs;
            }
            // Net surround change is +1 for the goal; the origin stops counting only
            // when the mover leaves it empty (height 1). A ground-level shuffle
            // between two queen-adjacent spots changes nothing and is not noisy.
            const bool ground_shuffle = from_touches_queen && from_height == 1;
            if (goal_touches_queen && !ground_shuffle && queen_occupied_neighs + 1 >= 5)
                return true;
        }

        // Cheap pin proxy (17x faster than the full articulation-point DFS, 98%
        // recall): the mover lands at ground level on a spot with exactly one
        // occupied neighbor that is an enemy ant/queen/mosquito/beetle. The origin
        // counts as an occupied neighbor of the goal unless the mover leaves it
        // empty (height 1). Climbs onto stacks never pin (the stack below keeps the
        // hive connected), which is why this requires an empty goal.
        int goal_occ = 0;
        int the_neigh = -1;
        for (int n : all_neighs(goal_loc)) {
            if (n == from_loc && from_height == 1)
                continue; // origin becomes empty after the move
            if (board.get_tile_on_board(n) != EMPTY_TILE) {
                ++goal_occ;
                the_neigh = n;
            }
        }
        if (goal_occ == 1 && the_neigh >= 0) {
            const u8 nt = board.get_tile_on_board(the_neigh);
            if (get_tile_color(nt) == enemy) {
                const Bug nb = get_tile_bug(nt);
                if (nb == Bug::ANT || nb == Bug::QUEEN || nb == Bug::MOSQUITO ||
                    nb == Bug::BEETLE) {
                    // Newly created pin only: at height 1 the origin may already hold
                    // the same single-enemy-AQMB configuration, in which case the move
                    // just relocates an existing pin. At height >= 2 the mover sat on
                    // top of a stack and cannot have been pinning anything.
                    if (from_height == 1) {
                        int from_occ = 0;
                        int from_neigh = -1;
                        for (int n : all_neighs(from_loc)) {
                            if (board.get_tile_on_board(n) != EMPTY_TILE) {
                                ++from_occ;
                                from_neigh = n;
                            }
                        }
                        if (from_occ == 1 && from_neigh >= 0) {
                            const u8 ft = board.get_tile_on_board(from_neigh);
                            if (get_tile_color(ft) == enemy) {
                                const Bug fb = get_tile_bug(ft);
                                if (fb == Bug::ANT || fb == Bug::QUEEN || fb == Bug::MOSQUITO ||
                                    fb == Bug::BEETLE)
                                    return false; // already pinning from the origin spot
                            }
                        }
                    }
                    return true;
                }
            }
        }
    }

    // Own queen escaping a semi-surround. The mover is the top tile at the origin,
    // so a covered queen correctly does not trigger this.
    if (get_tile_bug(from_tile) == Bug::QUEEN && get_tile_color(from_tile) == current_color &&
        count_occupied_neighs(board, from_loc) >= 5 && count_occupied_neighs(board, goal_loc) <= 3)
        return true;

    return false;
}

inline void add_moves(Board& board, const HexSet& ispinned, ActionArraySink& out_actions,
                      Color current_color, bool only_noisy) {
    HexSet& move_to_set = board.workspaces.move_to_set;
    HexSet& pillbug_throw_from = board.workspaces.pillbug_throw_from;
    HexSet& pillbug_throw_to = board.workspaces.pillbug_throw_to;
    HexSet& mosquito_throw_from = board.workspaces.mosquito_throw_from;
    HexSet& mosquito_throw_to = board.workspaces.mosquito_throw_to;

    const u8 wP = tile_from_info(Color::White, Bug::PILLBUG, 0);
    const u8 bP = tile_from_info(Color::Black, Bug::PILLBUG, 0);
    const u8 wM = tile_from_info(Color::White, Bug::MOSQUITO, 0);
    const u8 bM = tile_from_info(Color::Black, Bug::MOSQUITO, 0);

    const int wP_loc = board.get_loc(wP);
    const int bP_loc = board.get_loc(bP);
    const int my_pillbug_loc = (current_color == Color::White) ? wP_loc : bP_loc;
    const int my_mosquito_loc = board.get_loc((current_color == Color::White) ? wM : bM);

    pillbug_throw_from.clear();
    pillbug_throw_to.clear();
    if (my_pillbug_loc >= 0 && my_pillbug_loc != board.just_moved_loc)
        pillbug_moves_throw(board, my_pillbug_loc, board.ispinned, pillbug_throw_from,
                            pillbug_throw_to);

    mosquito_throw_from.clear();
    mosquito_throw_to.clear();

    if (my_mosquito_loc >= 0 && my_mosquito_loc != board.just_moved_loc &&
        get_tile_height(board.get_tile_on_board(my_mosquito_loc)) == 1) {
        const std::array<int, 6> mosq_neighs = all_neighs(my_mosquito_loc);
        bool mosq_can_throw = false;
        for (int n : mosq_neighs) {
            if (n == wP_loc || n == bP_loc) {
                mosq_can_throw = true;
                break;
            }
        }
        if (mosq_can_throw)
            pillbug_moves_throw(board, my_mosquito_loc, board.ispinned, mosquito_throw_from,
                                mosquito_throw_to);
    }

    const usize color_i = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    for (int bug = 1; bug <= 8; ++bug) {
        if (get_tile_bug_num(board.placeable_tiles[color_i][static_cast<usize>(bug - 1)]) == 0)
            continue;

        const u8 max_num = MAX_NUMS[static_cast<usize>(bug - 1)];
        for (u8 num = 0; num <= max_num; ++num) {
            const u8 semi_tile = tile_from_info_as_index(current_color, static_cast<Bug>(bug), num);
            const int loc = board.tile_locs[semi_tile];

            if (loc == NOT_PLACED)
                break;
            if (loc == UNDERGROUND || loc == board.just_moved_loc || loc == INVALID_LOC)
                continue;

            const u8 tile = board.get_tile_on_board(loc);
            const u8 height = get_tile_height(tile);

            move_to_set.clear();
            bugmoves(board, loc, bug, height, ispinned, move_to_set);

            if (pillbug_throw_from.get(loc)) {
                pillbug_throw_from.remove(loc);
                pillbug_throw_to.for_each_bit_set([&](int goal_loc) { move_to_set.set(goal_loc); });
            }
            if (mosquito_throw_from.get(loc)) {
                mosquito_throw_from.remove(loc);
                mosquito_throw_to.for_each_bit_set(
                    [&](int goal_loc) { move_to_set.set(goal_loc); });
            }

            const bool moves_are_climbs = height > 1;
            move_to_set.for_each_bit_set([&](int goal_loc) {
                // At qsearch leaves (only_noisy) keep only the tactically loud moves.
                // TODO: a move that adds the 5th tile around the enemy queen could get a
                // small qsearch extension budget (see data/QUIESCENCE_SEARCH_REPORT.md).
                if (only_noisy && !is_noisy_move(board, loc, goal_loc, current_color))
                    return;

                if (moves_are_climbs || board.get_tile_on_board(goal_loc) != EMPTY_TILE)
                    out_actions.push_back(Action::make_climb(loc, goal_loc));
                else
                    out_actions.push_back(Action::make_move(loc, goal_loc));
            });
        }
    }

    pillbug_throw_from.for_each_bit_set([&](int moving_loc) {
        pillbug_throw_to.for_each_bit_set(
            [&](int goal_loc) { out_actions.push_back(Action::make_move(moving_loc, goal_loc)); });
    });

    mosquito_throw_from.for_each_bit_set([&](int moving_loc) {
        mosquito_throw_to.for_each_bit_set([&](int goal_loc) {
            if (pillbug_throw_from.get(moving_loc) && pillbug_throw_to.get(goal_loc))
                return;
            out_actions.push_back(Action::make_move(moving_loc, goal_loc));
        });
    });
}

inline void for_placement_locs(Board& board, Color current_color, const auto& callback) {
    const usize me = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    const usize them = static_cast<usize>(static_cast<u8>(other_color(current_color)) - 1u);

    const HexSet& my_pieces = board.pieces[me];
    const HexSet& their_pieces = board.pieces[them];
    HexSet& no_placement_hs = board.workspaces.no_placement_hs;

    no_placement_hs.clear();

    their_pieces.for_each_bit_set([&](int loc) {
        const auto neighs = all_neighs(loc);
        no_placement_hs.set(loc);
        no_placement_hs.set(neighs[0]);
        no_placement_hs.set(neighs[1]);
        no_placement_hs.set(neighs[2]);
        no_placement_hs.set(neighs[3]);
        no_placement_hs.set(neighs[4]);
        no_placement_hs.set(neighs[5]);
    });

    my_pieces.for_each_bit_set([&](int loc) { no_placement_hs.set(loc); });

    my_pieces.for_each_bit_set([&](int loc) {
        const auto neighs = all_neighs(loc);
        for (int i = 0; i < 6; ++i) {
            const int neigh_loc = neighs[static_cast<usize>(i)];
            if (!no_placement_hs.get(neigh_loc)) {
                no_placement_hs.set(neigh_loc);
                callback(neigh_loc);
            }
        }
    });
}

inline void first_placements(const Board& board, ActionArraySink& out_actions,
                             Color current_color) {
    const usize color_i = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    for (u8 tile : board.placeable_tiles[color_i]) {
        if (tile != EMPTY_TILE && get_tile_bug(tile) != Bug::QUEEN)
            out_actions.push_back(Action::make_placement(MID, tile));
    }
}

inline void second_placements(const Board& board, ActionArraySink& out_actions,
                              Color current_color) {
    const usize color_i = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    for (int loc : all_neighs(MID)) {
        for (u8 tile : board.placeable_tiles[color_i]) {
            if (tile != EMPTY_TILE && get_tile_bug(tile) != Bug::QUEEN)
                out_actions.push_back(Action::make_placement(loc, tile));
        }
    }
}

inline void queen_placements(Board& board, ActionArraySink& out_actions, Color current_color) {
    const u8 queen_tile = (current_color == Color::White)
                              ? tile_from_info(Color::White, Bug::QUEEN, 0)
                              : tile_from_info(Color::Black, Bug::QUEEN, 0);

    for_placement_locs(board, current_color, [&](int placement_loc) {
        out_actions.push_back(Action::make_placement(placement_loc, queen_tile));
    });
}

// Quiescence filter for placements: a placement is "noisy" when it
//   - lands next to the enemy queen while that queen already has >= 4 occupied
//     neighbors (completing the surround), or
//   - is a pillbug placed next to our own queen.
[[nodiscard]] inline bool is_noisy_placement(Board& board, u8 tile, int placement_loc) {
    const Color current_color = board.current_color;

    const int enemy_queen_loc =
        (current_color == Color::White) ? board.queen_pos_black : board.queen_pos_white;
    if (enemy_queen_loc >= 0 && count_occupied_neighs(board, enemy_queen_loc) >= 4) {
        for (int neigh : all_neighs(enemy_queen_loc)) {
            if (neigh == placement_loc)
                return true;
        }
    }

    if (get_tile_bug(tile) == Bug::PILLBUG) {
        const int own_queen_loc =
            (current_color == Color::White) ? board.queen_pos_white : board.queen_pos_black;
        if (own_queen_loc >= 0) {
            for (int neigh : all_neighs(own_queen_loc)) {
                if (neigh == placement_loc)
                    return true;
            }
        }
    }

    return false;
}

inline void add_placements(Board& board, ActionArraySink& out_actions, Color current_color,
                           bool only_noisy) {
    const usize color_i = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    for_placement_locs(board, current_color, [&](int placement_loc) {
        for (u8 tile : board.placeable_tiles[color_i]) {
            if (tile == EMPTY_TILE)
                continue;
            if (only_noisy && !is_noisy_placement(board, tile, placement_loc))
                continue;
            out_actions.push_back(Action::make_placement(placement_loc, tile));
        }
    });
}

inline void valid_actions_general(Board& board, ActionArraySink& out_actions, Color current_color,
                                  bool only_noisy = false) {
    if (board.queen_placed[static_cast<usize>(static_cast<u8>(current_color) - 1u)]) {
        update_ispinned_general(board);
        add_moves(board, board.ispinned, out_actions, current_color, only_noisy);
    }

    add_placements(board, out_actions, current_color, only_noisy);

    if (out_actions.empty()) {
        out_actions.push_back(Action::make_pass());
    }
}

inline void get_valid_actions_impl(Board& board, ActionArraySink& out_actions, Color current_color,
                                   bool only_noisy = false) {
    if (board.gameover)
        return;

    const usize color_i = static_cast<usize>(static_cast<u8>(current_color) - 1u);
    const bool need_to_place_queen = !board.queen_placed[color_i] && board.turn == 4;
    const bool first_placement = board.ply == 1;
    const bool second_placement = board.ply == 2;

    if (need_to_place_queen)
        queen_placements(board, out_actions, current_color);
    else if (first_placement)
        first_placements(board, out_actions, current_color);
    else if (second_placement)
        second_placements(board, out_actions, current_color);
    else
        valid_actions_general(board, out_actions, current_color, only_noisy);
}

inline std::vector<Action> get_valid_actions(Board& board, Color current_color) {
    std::array<Action, VALID_BUFFER_SIZE> action_buffer{};
    board.action_index = 0;
    ActionArraySink sink{board, action_buffer};
    get_valid_actions_impl(board, sink, current_color);
    const usize action_count = static_cast<usize>(board.action_index);
    return std::vector<Action>(action_buffer.begin(),
                               action_buffer.begin() + static_cast<std::ptrdiff_t>(action_count));
}

inline std::vector<Action> get_valid_actions(Board& board) {
    return get_valid_actions(board, board.current_color);
}

// In-place zero-allocation version for hot paths (like search).
// Fills array buffer by mutating it; board.action_index is the action count.
inline void get_valid_actions_into(Board& board, std::array<Action, VALID_BUFFER_SIZE>& out_actions,
                                   Color current_color, bool only_noisy = false) {
    board.action_index = 0;
    ActionArraySink sink{board, out_actions};
    get_valid_actions_impl(board, sink, current_color, only_noisy);
}

inline void get_valid_actions_into(Board& board, std::array<Action, VALID_BUFFER_SIZE>& out_actions,
                                   bool only_noisy = false) {
    get_valid_actions_into(board, out_actions, board.current_color, only_noisy);
}

} // namespace intsect
