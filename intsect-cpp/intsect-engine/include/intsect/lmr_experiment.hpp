#pragma once

// TEMPORARY EXPERIMENT INSTRUMENTATION — vibe/lmr-experiment-conditions branch.
//
// Runtime-selectable LMR (late move reduction) condition variants, so a single
// binary can play many experiment variants in the arenant. The variant is chosen
// in selected_variant() (lmr_experiment.cpp): the env var INTSECT_LMR_VARIANT
// wins, then a "lmr-<name>" token in the executable's own file name, else
// "simple" (the baseline). Test binaries are copied to names like
// intsect-cli-test-lmr-loop.exe to select a variant.
//
// TODO(lmr-experiment): delete this file and lmr_experiment.cpp and inline the
// winning condition set as plain code before merging to main.

#include "intsect/action.hpp"
#include "intsect/board.hpp"
#include "intsect/move_generation.hpp"
#include "intsect/tile.hpp"
#include "intsect/types.hpp"

#include <array>
#include <bit>

namespace intsect::lmr_experiment {

enum class Variant : u8 {
    Simple,       // baseline: late moves (buffer index > 5) at depth_to_go > 3 lose one extra ply
    Loop,         // + full depth for moves that create a loop (wall off empty ring space)
    Elbow,        // + full depth for moves that fill an elbow (exactly 3 sequential occupied neighs)
    Notch,        // + full depth for moves that fill a notch (>= 2 occupied, one consecutive run)
    BugPlace,     // + full depth for placements of ant / beetle / mosquito
    AllPlace,     // + full depth for any placement
    Half,         // fractional: reduced moves cost 1.5 plies of depth_to_go (fixed-point)
    ThreeQuarter, // fractional: reduced moves cost 1.75 plies of depth_to_go
    NoPv,         // no reduction at PV nodes
    QueenAdj,     // + full depth when the move lands on / next to the defender's queen
    EqClose,      // + full depth when the defender's queen is close to surrounded (<= 2 free)
    MqClose,      // + full depth when the mover's queen is close to surrounded (<= 2 free)
    NoClimb,      // + full depth for climb actions
    NoBeta,       // skip the fail-high re-search when the reduced score already >= beta
    Combo,        // combination: allplace (any placement) + eqclose (defender's queen <= 2 free)
    TwoAndAHalf,  // fractional: reduced moves cost 2.5 plies of depth_to_go (1.5 extra)
    Early,        // LMR depth threshold > 2 plies instead of > 3 (activates one ply earlier)
};

[[nodiscard]] Variant selected_variant();

// Human-readable name of a variant (for the CLI info greeting during experiments).
[[nodiscard]] const char* variant_name(Variant variant) noexcept;

// Occupied-neighbor ring mask of loc: bit i set iff all_neighs(loc)[i] is occupied.
// all_neighs returns the ring in order (E, SE, SW, W, NW, NE); consecutive indices
// (mod 6) are mutually adjacent hexes.
[[nodiscard]] inline u8 occupied_neigh_mask(const Board& board, int loc) noexcept {
    const std::array<int, 6> neighs = all_neighs(loc);
    u8 mask = 0;
    for (int i = 0; i < 6; ++i) {
        if (board.get_tile_on_board(neighs[static_cast<usize>(i)]) != EMPTY_TILE) {
            mask = static_cast<u8>(mask | static_cast<u8>(1u << i));
        }
    }
    return mask;
}

// True when two occupied neighbors sit at ring indices that are not next to each
// other: the move walls off the empty ring space between them, creating a loop
// that encloses empty hexes.
[[nodiscard]] inline bool creates_loop(u8 mask) noexcept {
    for (int i = 0; i < 6; ++i) {
        if ((mask & static_cast<u8>(1u << i)) == 0) {
            continue;
        }
        for (int j = i + 1; j < 6; ++j) {
            if ((mask & static_cast<u8>(1u << j)) == 0) {
                continue;
            }
            const int diff = j - i;
            if (diff != 1 && diff != 5) {
                return true;
            }
        }
    }
    return false;
}

// True when the mask contains a run of at least run_len consecutive occupied ring
// neighbors (the ring wraps around).
[[nodiscard]] inline bool has_consecutive_run(u8 mask, int run_len) noexcept {
    for (int start = 0; start < 6; ++start) {
        bool all_set = true;
        for (int k = 0; k < run_len; ++k) {
            if ((mask & static_cast<u8>(1u << ((start + k) % 6))) == 0) {
                all_set = false;
                break;
            }
        }
        if (all_set) {
            return true;
        }
    }
    return false;
}

// On the post-move board current_color is the side to move (the defender), so the
// defender's queen is current_color's queen and the mover's queen is the other one.
// Queens not on the board yet have a negative loc (NOT_PLACED / UNDERGROUND).
[[nodiscard]] inline int defender_queen_loc(const Board& board) noexcept {
    return board.current_color == Color::White ? board.queen_pos_white : board.queen_pos_black;
}

[[nodiscard]] inline int mover_queen_loc(const Board& board) noexcept {
    return board.current_color == Color::White ? board.queen_pos_black : board.queen_pos_white;
}

// Free (empty) neighbor spots around loc; a queen that is not on the board counts
// as fully free so "close to surrounded" conditions do not trigger for it.
[[nodiscard]] inline int free_neighbor_count(const Board& board, int loc) noexcept {
    if (loc < 0) {
        return 6;
    }
    int free_spots = 0;
    for (const int n : all_neighs(loc)) {
        if (board.get_tile_on_board(n) == EMPTY_TILE) {
            ++free_spots;
        }
    }
    return free_spots;
}

// True when the action's destination is loc itself (e.g. a climb onto the queen)
// or a hex adjacent to loc.
[[nodiscard]] inline bool lands_on_or_next_to(const Action& action, int loc) noexcept {
    if (loc < 0) {
        return false;
    }
    if (action.to == loc) {
        return true;
    }
    for (const int n : all_neighs(loc)) {
        if (n == action.to) {
            return true;
        }
    }
    return false;
}

// Placements of the highly mobile bugs (ant, beetle, mosquito).
[[nodiscard]] inline bool is_mobility_placement(const Action& action) noexcept {
    if (action.kind != ActionKind::PLACEMENT) {
        return false;
    }
    const Bug bug = get_tile_bug(action.tile);
    return bug == Bug::ANT || bug == Bug::BEETLE || bug == Bug::MOSQUITO;
}

} // namespace intsect::lmr_experiment
