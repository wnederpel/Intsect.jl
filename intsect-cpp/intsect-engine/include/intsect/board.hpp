#pragma once

#include "action.hpp"
#include "hex_set.hpp"
#include "tile.hpp"
#include "types.hpp"

#include <algorithm>
#include <array>

namespace intsect {

inline constexpr int HISTORY_BUFFER_SIZE = 600;
// Max pieces that can be under a single tile. Only beetles and mosquitoes
// (copying a beetle) can end a move on an occupied hex: ladybug moves end on
// empty hexes (step-3 targets), pillbug throws target empty hexes and move
// only ground pieces, and queen/spider/ant/grasshopper moves are ground moves
// to empty hexes. So the tallest possible stack is 1 base piece + 4 beetles
// (2 per color) + 2 mosquitoes (1 per color) = 7 pieces, i.e. 6 under the
// top tile. The old value 4 overflowed: do_climb had no bounds check and the
// write at depth 5 landed in the next hex's underworld row (intra-object
// overflow, invisible to ASan), corrupting piece locations and surfacing as
// "Cannot parse" / "Illegal move" arenant errors. do_climb keeps an explicit
// bounds check as a hard safety net at this exact bound.
inline constexpr int MAX_UNDERWORLD_DEPTH = 6;
inline constexpr usize MOVE_STORE_SIZE = 4096;
inline constexpr usize PINNED_STORE_SIZE = 4096;
inline constexpr usize MOVE_STORE_MASK = MOVE_STORE_SIZE - 1;
inline constexpr usize PINNED_STORE_MASK = PINNED_STORE_SIZE - 1;

struct MoveStoreEntry {
    u64 location_hash = 0;
    HexSet ant_reachable_hs{};
};

struct PinnedStoreEntry {
    u64 location_hash = 0;
    HexSet pinned_pieces_hs{};
};

struct MoveGenWorkspaces {
    HexSet move_to_set{};
    HexSet no_placement_hs{};
    HexSet pillbug_throw_from{};
    HexSet pillbug_throw_to{};
    HexSet mosquito_throw_from{};
    HexSet mosquito_throw_to{};
    HexSet ladybug_visited_step_2{};
    HexSet ispinned_visited{};

    std::array<int, GRID_SIZE> ant_stack{};
    std::array<int, GRID_SIZE> depth_dict{};
    std::array<int, GRID_SIZE> low_dict{};
    std::array<int, GRID_SIZE> parent_dict{};
};

namespace detail {

inline constexpr u64 split_mix64(u64 x) noexcept {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

inline constexpr bool variant_has_mosquito(Variant variant) noexcept {
    return (static_cast<u8>(variant) & static_cast<u8>(Variant::M)) != 0u;
}

inline constexpr bool variant_has_ladybug(Variant variant) noexcept {
    return (static_cast<u8>(variant) & static_cast<u8>(Variant::L)) != 0u;
}

inline constexpr bool variant_has_pillbug(Variant variant) noexcept {
    return (static_cast<u8>(variant) & static_cast<u8>(Variant::P)) != 0u;
}

inline constexpr bool is_valid_shifted_tile(u8 shifted_tile) noexcept {
    const u8 tile = static_cast<u8>(shifted_tile << INDEX_SHIFT);
    const Bug bug = get_tile_bug(tile);
    const u8 bug_no = get_tile_bug_num(tile);

    if (bug == Bug::QUEEN || bug == Bug::LADYBUG || bug == Bug::MOSQUITO || bug == Bug::PILLBUG)
        return bug_no == 0u;
    if (bug == Bug::BEETLE || bug == Bug::SPIDER)
        return bug_no <= 1u;
    if (bug == Bug::GRASSHOPPER || bug == Bug::ANT)
        return bug_no <= 2u;
    return false;
}

inline constexpr u64 piece_hash_value(u8 tile_without_height, int loc,
                                      int underworld_height) noexcept {
    // Julia indexes HASH_VALUES with [tile>>2 + height*36 + loc*36*7].
    const u8 shifted_tile = static_cast<u8>(tile_without_height >> INDEX_SHIFT);
    const int safe_height = std::clamp(underworld_height, 0, MAX_UNDERWORLD_DEPTH);
    const u64 seed = static_cast<u64>(shifted_tile) + static_cast<u64>(safe_height) * 36ull +
                     static_cast<u64>(loc) * 36ull * 7ull;
    return split_mix64(seed);
}

inline constexpr u64 location_hash_value(int loc) noexcept {
    return split_mix64(0x123456789abcdef0ull ^ static_cast<u64>(loc));
}

inline constexpr u64 color_hash_value() noexcept {
    return split_mix64(0xf00dcafe12345678ull);
}

inline constexpr u64 just_moved_hash_value(int loc) noexcept {
    return split_mix64(0x55aa00ff11223344ull ^ static_cast<u64>(loc));
}

} // namespace detail

struct Board {
    std::array<u8, GRID_SIZE> tiles{};
    std::array<int, 36> tile_locs{};

    int just_moved_loc = INVALID_LOC;
    Color current_color = Color::White;
    std::array<bool, 2> queen_placed{false, false};
    u16 ply = 1;
    int turn = 1;
    bool gameover = false;
    Color victor = Color::None;

    std::array<Action, HISTORY_BUFFER_SIZE> history{};
    std::array<u64, HISTORY_BUFFER_SIZE> hash_history{};

    std::array<std::array<u8, MAX_UNDERWORLD_DEPTH>, GRID_SIZE> underworld{};
    std::array<u8, GRID_SIZE> underworld_sizes{};

    std::array<std::array<u8, BUGS_IN_PLAY>, 2> placeable_tiles{};

    HexSet ispinned{};
    std::array<HexSet, 2> pieces{};

    int queen_pos_white = NOT_PLACED;
    int queen_pos_black = NOT_PLACED;

    u64 hash = 0;
    u64 location_hash = 0;

    std::array<MoveStoreEntry, MOVE_STORE_SIZE> move_store{};
    std::array<PinnedStoreEntry, PINNED_STORE_SIZE> pinned_store{};
    MoveGenWorkspaces workspaces{};

    usize action_index = 0; // Next position in the zero-based action buffer

    Variant variant = Variant::MLP;

    Board() {
        tiles.fill(EMPTY_TILE);
        tile_locs.fill(NOT_PLACED);
        for (int i = 0; i < 36; ++i) {
            if (!detail::is_valid_shifted_tile(static_cast<u8>(i)))
                tile_locs[static_cast<usize>(i)] = INVALID_LOC;
        }
        for (usize i = 0; i < GRID_SIZE; i++) {
            underworld[i].fill(EMPTY_TILE);
        }

        placeable_tiles[0] = {tile_from_info(Color::White, Bug::ANT, 0),
                              tile_from_info(Color::White, Bug::GRASSHOPPER, 0),
                              tile_from_info(Color::White, Bug::BEETLE, 0),
                              tile_from_info(Color::White, Bug::SPIDER, 0),
                              tile_from_info(Color::White, Bug::QUEEN, 0),
                              tile_from_info(Color::White, Bug::LADYBUG, 0),
                              tile_from_info(Color::White, Bug::PILLBUG, 0),
                              tile_from_info(Color::White, Bug::MOSQUITO, 0)};
        placeable_tiles[1] = {tile_from_info(Color::Black, Bug::ANT, 0),
                              tile_from_info(Color::Black, Bug::GRASSHOPPER, 0),
                              tile_from_info(Color::Black, Bug::BEETLE, 0),
                              tile_from_info(Color::Black, Bug::SPIDER, 0),
                              tile_from_info(Color::Black, Bug::QUEEN, 0),
                              tile_from_info(Color::Black, Bug::LADYBUG, 0),
                              tile_from_info(Color::Black, Bug::PILLBUG, 0),
                              tile_from_info(Color::Black, Bug::MOSQUITO, 0)};

        apply_variant_filter();
        recompute_piece_sets();
        recompute_hashes();
    }

    explicit Board(Variant v) : Board() {
        variant = v;
        apply_variant_filter();
    }

    [[nodiscard]] u8 get_tile_on_board(int loc) const noexcept {
        return tiles[static_cast<usize>(loc)];
    }

    void set_tile_on_board(int loc, u8 tile) noexcept {
        tiles[static_cast<usize>(loc)] = tile;
    }

    [[nodiscard]] int get_loc(u8 tile_without_height) const noexcept {
        return tile_locs[static_cast<usize>(tile_without_height >> INDEX_SHIFT)];
    }

    void set_loc(u8 tile_without_height, int loc) noexcept {
        tile_locs[static_cast<usize>(tile_without_height >> INDEX_SHIFT)] = loc;
    }

    // Locates a piece by tile (height bits are stripped), including pieces buried
    // in a stack's underworld: a buried piece still denotes its stack's hex, which
    // is what UHP movestring references need (external engines reference pieces by
    // name regardless of burial). Returns NOT_PLACED for pieces never placed, and
    // UNDERGROUND if buried but not found (should not happen). Not hot-path: the
    // underworld scan is O(board), only used by movestring parsing.
    [[nodiscard]] int find_piece_loc(u8 tile) const noexcept {
        const int loc = get_loc(tile);
        if (loc != UNDERGROUND) {
            return loc;
        }
        const u8 key = static_cast<u8>(tile >> INDEX_SHIFT);
        for (int l = 0; l < GRID_SIZE; ++l) {
            const usize idx = static_cast<usize>(l);
            const usize size = underworld_sizes[idx];
            for (usize i = 0; i < size; ++i) {
                const u8 t = underworld[idx][i];
                if (t != EMPTY_TILE && static_cast<u8>(t >> INDEX_SHIFT) == key) {
                    return l;
                }
            }
        }
        return UNDERGROUND;
    }

    [[nodiscard]] u64 full_hash() const noexcept {
        u64 out = hash;
        if (current_color == Color::Black)
            out ^= detail::color_hash_value();

        if (just_moved_loc >= 0) {
            const u8 tile = get_tile_on_board(just_moved_loc);
            if (tile != EMPTY_TILE && get_tile_color(tile) == current_color)
                out ^= detail::just_moved_hash_value(just_moved_loc);
        }
        return out;
    }

    // Excludes variant (config).
    [[nodiscard]] bool equivalent_state(const Board& other) const noexcept {
        return tiles == other.tiles && tile_locs == other.tile_locs &&
               just_moved_loc == other.just_moved_loc && current_color == other.current_color &&
               queen_placed == other.queen_placed && ply == other.ply && turn == other.turn &&
               gameover == other.gameover && victor == other.victor &&
               underworld == other.underworld && underworld_sizes == other.underworld_sizes &&
               placeable_tiles == other.placeable_tiles && ispinned == other.ispinned &&
               pieces == other.pieces && queen_pos_white == other.queen_pos_white &&
               queen_pos_black == other.queen_pos_black && hash == other.hash &&
               location_hash == other.location_hash && history == other.history &&
               hash_history == other.hash_history;
    }

    bool do_action(const Action& action) {
        bool applied = false;
        switch (action.kind) {
        case ActionKind::PLACEMENT:
            applied = do_placement(action);
            break;
        case ActionKind::MOVE:
            applied = do_move(action);
            break;
        case ActionKind::CLIMB:
            applied = do_climb(action);
            break;
        case ActionKind::PASS:
            applied = do_pass(action);
            break;
        }

        if (!applied)
            return false;

        history[static_cast<usize>(ply) - 1u] = action;

        post_action_update(action);
        return true;
    }

    bool undo() {
        if (ply == 1)
            return false;

        const Action action = history[static_cast<usize>(ply) - 2u];
        history[static_cast<usize>(ply) - 2u] = Action{};
        hash_history[static_cast<usize>(ply) - 2u] = 0;

        switch (action.kind) {
        case ActionKind::PLACEMENT:
            undo_placement(action);
            break;
        case ActionKind::MOVE:
            undo_move(action);
            break;
        case ActionKind::CLIMB:
            undo_climb(action);
            break;
        case ActionKind::PASS:
            undo_pass(action);
            break;
        }

        reverse_post_action_general_update();

        // This assumes the color is already back at the color that made the change.
        inverse_post_action_hexset_and_hash_update(action);

        just_moved_loc = (ply == 1) ? INVALID_LOC : history[static_cast<usize>(ply) - 2u].to;

        // check_gameover recomputes queen_pos_white/black from restored tile locations.
        gameover = false;
        victor = Color::None;
        check_gameover(true);
        return true;
    }

  private:
    [[nodiscard]] static bool is_valid_loc(int loc) noexcept {
        return loc >= 0 && loc < GRID_SIZE;
    }

    [[nodiscard]] static usize color_index(Color c) noexcept {
        return static_cast<usize>(static_cast<u8>(c) - 1u);
    }

    void apply_variant_filter() noexcept {
        if (!detail::variant_has_ladybug(variant)) {
            placeable_tiles[0][5] = EMPTY_TILE;
            placeable_tiles[1][5] = EMPTY_TILE;
        }
        if (!detail::variant_has_pillbug(variant)) {
            placeable_tiles[0][6] = EMPTY_TILE;
            placeable_tiles[1][6] = EMPTY_TILE;
        }
        if (!detail::variant_has_mosquito(variant)) {
            placeable_tiles[0][7] = EMPTY_TILE;
            placeable_tiles[1][7] = EMPTY_TILE;
        }
    }

    [[nodiscard]] bool do_placement(const Action& action) {
        if (!is_valid_loc(action.to))
            return false;
        if (get_tile_on_board(action.to) != EMPTY_TILE)
            return false;

        set_tile_on_board(action.to, action.tile);
        set_loc(action.tile, action.to);
        if (get_tile_bug(action.tile) == Bug::QUEEN)
            queen_placed[color_index(current_color)] = true;

        const usize color_i = color_index(current_color);
        const usize bug_i = static_cast<usize>(static_cast<u8>(get_tile_bug(action.tile)) - 1u);
        placeable_tiles[color_i][bug_i] = next_bug_num(action.tile);
        return true;
    }

    [[nodiscard]] bool do_move(const Action& action) {
        if (!is_valid_loc(action.from) || !is_valid_loc(action.to))
            return false;

        const u8 moving_tile = get_tile_on_board(action.from);
        if (moving_tile == EMPTY_TILE)
            return false;
        // A move is only legal for a ground piece onto an empty hex. Without
        // this guard a MOVE applied to a stacked piece (or onto an occupied
        // hex) silently orphans the underworld / overwrites a piece.
        if (get_tile_on_board(action.to) != EMPTY_TILE ||
            underworld_sizes[static_cast<usize>(action.from)] != 0)
            return false;

        set_tile_on_board(action.to, moving_tile);
        set_tile_on_board(action.from, EMPTY_TILE);
        set_loc(moving_tile, action.to);
        return true;
    }

    [[nodiscard]] bool do_climb(const Action& action) {
        if (!is_valid_loc(action.from) || !is_valid_loc(action.to))
            return false;

        const usize idx_from = static_cast<usize>(action.from);
        const usize idx_to = static_cast<usize>(action.to);
        // Bounds check before any mutation: burying one more piece must fit in
        // the underworld row, otherwise the write lands in the next hex's slots.
        if (underworld_sizes[idx_to] >= static_cast<u8>(MAX_UNDERWORLD_DEPTH))
            return false;
        const u8 burrowed_tile = get_tile_on_board(action.to);
        u8 moving_tile = get_tile_on_board(action.from);
        if (moving_tile == EMPTY_TILE)
            return false;

        if (burrowed_tile != EMPTY_TILE) {
            underworld[idx_to][underworld_sizes[idx_to]++] = burrowed_tile;
            set_loc(burrowed_tile, UNDERGROUND);
        }

        if (get_tile_height(moving_tile) > 1u) {
            if (underworld_sizes[idx_from] == 0)
                return false;
            const u8 released_tile = underworld[idx_from][--underworld_sizes[idx_from]];
            underworld[idx_from][underworld_sizes[idx_from]] = EMPTY_TILE;
            set_tile_on_board(action.from, released_tile);
            set_loc(released_tile, action.from);
        } else {
            set_tile_on_board(action.from, EMPTY_TILE);
        }

        const u8 old_height = get_tile_height(moving_tile);
        // Stored height bits after the climb must be min(sizes, 3) -- the same
        // function undo_climb restores -- so that do/undo round-trips are
        // byte-exact. The old cap of 3 here stored min(sizes, 2), which drifted
        // the height bits during search (do/undo cycles) while the zobrist hash
        // strips height bits, so the drift was invisible to the TT but changed
        // exact-height consumers like can_slide_high: two engines with
        // different search histories disagreed on valid moves ("Illegal move"
        // arenant errors). Cap 4 uses the full 2-bit range (height = stored+1).
        const u8 new_height = static_cast<u8>(std::min<usize>(underworld_sizes[idx_to] + 1, 4u));
        moving_tile = static_cast<u8>((moving_tile - old_height) + new_height);

        set_tile_on_board(action.to, moving_tile);
        set_loc(moving_tile, action.to);
        return true;
    }

    [[nodiscard]] bool do_pass(const Action&) noexcept {
        return true;
    }

    void undo_placement(const Action& action) {
        set_tile_on_board(action.to, EMPTY_TILE);
        set_loc(action.tile, NOT_PLACED);

        if (get_tile_bug(action.tile) == Bug::QUEEN) {
            const Color tile_color = get_tile_color(action.tile);
            queen_placed[color_index(tile_color)] = false;
        }

        const usize color_i = color_index(get_tile_color(action.tile));
        const usize bug_i = static_cast<usize>(static_cast<u8>(get_tile_bug(action.tile)) - 1u);
        placeable_tiles[color_i][bug_i] = action.tile;
    }

    void undo_move(const Action& action) {
        const u8 moving_tile = get_tile_on_board(action.to);
        set_tile_on_board(action.to, EMPTY_TILE);
        set_tile_on_board(action.from, moving_tile);
        set_loc(moving_tile, action.from);
    }

    void undo_climb(const Action& action) {
        const usize idx_from = static_cast<usize>(action.from);
        const usize idx_to = static_cast<usize>(action.to);
        const u8 burrowed_tile = get_tile_on_board(action.from);
        u8 moving_tile = get_tile_on_board(action.to);

        if (burrowed_tile != EMPTY_TILE) {
            underworld[idx_from][underworld_sizes[idx_from]++] = burrowed_tile;
            set_loc(burrowed_tile, UNDERGROUND);
        }

        if (get_tile_height(moving_tile) > 1u) {
            if (underworld_sizes[idx_to] > 0) {
                const u8 released_tile = underworld[idx_to][--underworld_sizes[idx_to]];
                underworld[idx_to][underworld_sizes[idx_to]] = EMPTY_TILE;
                set_tile_on_board(action.to, released_tile);
                set_loc(released_tile, action.to);
            } else {
                set_tile_on_board(action.to, EMPTY_TILE);
            }
        } else {
            set_tile_on_board(action.to, EMPTY_TILE);
        }

        // Restored stored height bits = min(sizes, 3): the exact inverse of
        // do_climb's assignment (see there), keeping do/undo byte-exact.
        const u8 old_height = static_cast<u8>(get_tile_height(moving_tile) - 1u);
        const u8 new_height = static_cast<u8>(std::min<usize>(underworld_sizes[idx_from], 3u));
        moving_tile = static_cast<u8>(moving_tile + new_height - old_height);

        set_tile_on_board(action.from, moving_tile);
        set_loc(moving_tile, action.from);
    }

    void undo_pass(const Action&) noexcept {}

    void reverse_post_action_general_update() {
        if (current_color == Color::White) {
            current_color = Color::Black;
            --turn;
        } else {
            current_color = Color::White;
        }
        --ply;
    }

    void post_action_update(const Action& action) {
        post_action_hexset_and_hash_update(action);
        post_action_pillbug_update(action);
        post_action_general_update();
    }

    void post_action_general_update() {
        check_gameover(false);
        ++ply;
        if (current_color == Color::White) {
            current_color = Color::Black;
        } else {
            current_color = Color::White;
            ++turn;
        }
        hash_history[static_cast<usize>(ply) - 2u] = full_hash();
        check_draw();
    }

    void post_action_pillbug_update(const Action& action) {
        just_moved_loc = action.to;
    }

    void post_action_hexset_and_hash_update(const Action& action) {
        const auto toggle_tile_on_hex_set = [this](Color color, int loc) {
            pieces[color_index(color)].toggle(loc);
        };
        const auto tile_without_height = [](u8 tile) {
            return static_cast<u8>(tile & static_cast<u8>(~HEIGHT_MASK));
        };
        const auto xor_piece_hash = [this](u8 tile_no_height, int loc, int under_height) {
            hash ^= detail::piece_hash_value(tile_no_height, loc, under_height);
        };
        const auto xor_location_hash = [this](int loc) {
            location_hash ^= detail::location_hash_value(loc);
        };

        // Incremental state maintenance (Julia parity): after do_* has already
        // applied board mutations, XOR out/in only the affected top-piece and
        // occupancy contributions instead of recomputing full piece sets/hashes.
        // Placement uses current_color directly, Move infers moved color from
        // the tile now on action.to (pillbug can move opponent pieces), and
        // Climb uses underworld heights as they stand post-move.

        switch (action.kind) {
        case ActionKind::PLACEMENT:
            // This assumes the color is not yet changed.
            toggle_tile_on_hex_set(current_color, action.to);
            xor_piece_hash(tile_without_height(action.tile), action.to, 0);
            xor_location_hash(action.to);
            break;
        case ActionKind::MOVE: {
            // This is not necessarily the current color, because the pillbug can move other pieces.
            const u8 moved_tile = get_tile_on_board(action.to);
            const Color moved_color = get_tile_color(moved_tile);
            const u8 moved_tile_no_height = tile_without_height(moved_tile);

            toggle_tile_on_hex_set(moved_color, action.to);
            toggle_tile_on_hex_set(moved_color, action.from);

            xor_piece_hash(moved_tile_no_height, action.to, 0);
            xor_piece_hash(moved_tile_no_height, action.from, 0);

            xor_location_hash(action.to);
            xor_location_hash(action.from);
            break;
        }
        case ActionKind::CLIMB: {
            const usize from_idx = static_cast<usize>(action.from);
            const usize to_idx = static_cast<usize>(action.to);
            const u8 opened_tile = get_tile_on_board(action.from);
            const u8 moved_tile = get_tile_on_board(action.to);
            const u8 moved_tile_no_height = tile_without_height(moved_tile);

            // This is necessarily the current color, because the pillbug cannot make climbs.
            const Color moved_color = current_color;

            toggle_tile_on_hex_set(moved_color, action.from);
            if (opened_tile != EMPTY_TILE) {
                // This is like a color tile was placed at the moving loc.
                toggle_tile_on_hex_set(get_tile_color(opened_tile), action.from);
            } else {
                // The opened tile is empty so the location has to be removed from the location
                // hash.
                xor_location_hash(action.from);
            }

            if (get_tile_height(moved_tile) > 1u) {
                const u8 covered_tile = underworld[to_idx][underworld_sizes[to_idx] - 1u];
                // This is like a color tile was removed at the goal loc.
                toggle_tile_on_hex_set(get_tile_color(covered_tile), action.to);
            } else {
                // The height is zero, so there was no tile at the goal loc, add it to the location
                // hash.
                xor_location_hash(action.to);
            }
            toggle_tile_on_hex_set(moved_color, action.to);

            xor_piece_hash(moved_tile_no_height, action.to,
                           static_cast<int>(underworld_sizes[to_idx]));

            const int old_from_underworld_height = static_cast<int>(underworld_sizes[from_idx]) +
                                                   ((opened_tile != EMPTY_TILE) ? 1 : 0);
            xor_piece_hash(moved_tile_no_height, action.from, old_from_underworld_height);
            break;
        }
        case ActionKind::PASS:
            break;
        }
    }

    void inverse_post_action_hexset_and_hash_update(const Action& action) {
        const auto toggle_tile_on_hex_set = [this](Color color, int loc) {
            pieces[color_index(color)].toggle(loc);
        };
        const auto tile_without_height = [](u8 tile) {
            return static_cast<u8>(tile & static_cast<u8>(~HEIGHT_MASK));
        };
        const auto xor_piece_hash = [this](u8 tile_no_height, int loc, int under_height) {
            hash ^= detail::piece_hash_value(tile_no_height, loc, under_height);
        };
        const auto xor_location_hash = [this](int loc) {
            location_hash ^= detail::location_hash_value(loc);
        };

        switch (action.kind) {
        case ActionKind::PLACEMENT:
            // This assumes the color is already back at the color that made the change.
            toggle_tile_on_hex_set(current_color, action.to);
            xor_piece_hash(tile_without_height(action.tile), action.to, 0);
            xor_location_hash(action.to);
            break;

        case ActionKind::MOVE: {
            const int goal_loc = action.to;
            const int moving_loc = action.from;

            // This is not necessarily the current color, because the pillbug can move other pieces.
            const u8 moved_tile = get_tile_on_board(moving_loc);
            const Color moved_color = get_tile_color(moved_tile);
            const u8 moved_tile_no_height = tile_without_height(moved_tile);

            toggle_tile_on_hex_set(moved_color, goal_loc);
            toggle_tile_on_hex_set(moved_color, moving_loc);

            // The moved tile is now back at the moving loc.
            xor_piece_hash(moved_tile_no_height, goal_loc, 0);
            xor_piece_hash(moved_tile_no_height, moving_loc, 0);

            xor_location_hash(goal_loc);
            xor_location_hash(moving_loc);
            break;
        }

        case ActionKind::CLIMB: {
            const int goal_loc = action.to;
            const int moving_loc = action.from;
            const usize goal_idx = static_cast<usize>(goal_loc);
            const usize moving_idx = static_cast<usize>(moving_loc);

            // This assumes the color is already back at the color that made the change.
            const u8 opened_tile = get_tile_on_board(goal_loc);
            const u8 moved_tile = get_tile_on_board(moving_loc);
            const u8 moved_tile_no_height = tile_without_height(moved_tile);

            // This is necessarily the current color, because the pillbug cannot make throw moves.
            const Color moved_color = current_color;

            toggle_tile_on_hex_set(moved_color, goal_loc);
            if (opened_tile != EMPTY_TILE) {
                // This is like a color tile was placed at the goal loc.
                toggle_tile_on_hex_set(get_tile_color(opened_tile), goal_loc);
            } else {
                // There is nothing at the goal loc anymore, remove it from the location hash.
                xor_location_hash(goal_loc);
            }

            if (get_tile_height(moved_tile) > 1u) {
                const u8 covered_tile = underworld[moving_idx][underworld_sizes[moving_idx] - 1u];
                // This is like a color tile was removed at the moving loc.
                toggle_tile_on_hex_set(get_tile_color(covered_tile), moving_loc);
            } else {
                // The tile was new at the goal loc, add it to the location hash.
                xor_location_hash(moving_loc);
            }
            toggle_tile_on_hex_set(moved_color, moving_loc);

            // To correctly undo the hash change, use the heights as they were before the undo.
            const int old_goal_loc_height = static_cast<int>(underworld_sizes[goal_idx]) +
                                            ((opened_tile != EMPTY_TILE) ? 1 : 0);
            const int old_moving_loc_height = static_cast<int>(underworld_sizes[moving_idx]);

            xor_piece_hash(moved_tile_no_height, goal_loc, old_goal_loc_height);
            xor_piece_hash(moved_tile_no_height, moving_loc, old_moving_loc_height);
            break;
        }

        case ActionKind::PASS:
            break;
        }
    }

    void check_draw() {
        const u64 h = full_hash();
        int count = 0;
        for (int i = static_cast<int>(ply) - 2; i >= 0; i -= 2) {
            if (hash_history[static_cast<usize>(i)] == h)
                ++count;
        }
        if (count >= 3) {
            gameover = true;
            victor = Color::Draw;
        }
    }

    void check_gameover(bool undoing) {
        const u8 white_q = tile_from_info(Color::White, Bug::QUEEN, 0);
        const u8 black_q = tile_from_info(Color::Black, Bug::QUEEN, 0);

        int wq_loc = get_loc(white_q);
        int bq_loc = get_loc(black_q);
        if (wq_loc == UNDERGROUND) {
            wq_loc = queen_pos_white;
        } else {
            queen_pos_white = wq_loc;
        }
        if (bq_loc == UNDERGROUND) {
            bq_loc = queen_pos_black;
        } else {
            queen_pos_black = bq_loc;
        }
        if (undoing) {
            // We only need to update the queen locs when undoing, no need to check for gameover
            return;
        }
        if (wq_loc >= 0 && surrounded(wq_loc)) {
            gameover = true;
            victor = Color::Black;
        }
        if (bq_loc >= 0 && surrounded(bq_loc)) {
            gameover = true;
            victor = Color::White;
        }
    }

    [[nodiscard]] bool surrounded(int loc) const {
        constexpr std::array<Direction, 6> dirs = {Direction::E, Direction::SE, Direction::SW,
                                                   Direction::W, Direction::NW, Direction::NE};
        for (Direction d : dirs) {
            const int n = apply_direction(loc, d);
            if (get_tile_on_board(n) == EMPTY_TILE)
                return false;
        }
        return true;
    }

    void recompute_piece_sets() noexcept {
        pieces[0].clear();
        pieces[1].clear();
        for (int loc = 0; loc < GRID_SIZE; ++loc) {
            const u8 tile = get_tile_on_board(loc);
            if (tile == EMPTY_TILE)
                continue;
            const Color color = get_tile_color(tile);
            pieces[color_index(color)].set(loc);
        }
    }

    void recompute_hashes() noexcept {
        hash = 0;
        location_hash = 0;
        for (int loc = 0; loc < GRID_SIZE; ++loc) {
            const u8 tile = get_tile_on_board(loc);
            if (tile == EMPTY_TILE)
                continue;

            const int under_height = static_cast<int>(underworld_sizes[static_cast<usize>(loc)]);
            const u8 tile_without_height = static_cast<u8>(tile & static_cast<u8>(~HEIGHT_MASK));
            hash ^= detail::piece_hash_value(tile_without_height, loc, under_height);
            location_hash ^= detail::location_hash_value(loc);
        }
    }
};

} // namespace intsect