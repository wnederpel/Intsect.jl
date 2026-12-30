#include "intsect/board.hpp"
#include "intsect/game_string.hpp"
#include "intsect/move_generation.hpp"
#include "intsect/search.hpp"
#include "intsect/transposition_table.hpp"

#include <doctest/doctest.h>

#include <memory>
#include <vector>

using namespace intsect;

namespace {

// Invariants that must hold for every hex after any action:
// - underworld depth within array bounds (OOB write otherwise)
// - no orphaned underworld under an empty hex
// - height bits consistent with stack depth: ground piece -> height 1,
//   stacked piece -> height >= 2 (move gen and the movestring parser rely on
//   this to distinguish MOVE from CLIMB)
// - global piece conservation
int check_board_invariants(const Board& board, int expected_pieces) {
    int failures = 0;
    int pieces = 0;
    for (int l = 0; l < GRID_SIZE; ++l) {
        const usize idx = static_cast<usize>(l);
        const usize sizes = board.underworld_sizes[idx];
        const u8 top = board.get_tile_on_board(l);
        if (sizes > static_cast<usize>(MAX_UNDERWORLD_DEPTH)) {
            MESSAGE("loc ", l, ": underworld_sizes ", sizes, " exceeds MAX ", MAX_UNDERWORLD_DEPTH);
            ++failures;
        }
        if (top == EMPTY_TILE) {
            if (sizes != 0) {
                MESSAGE("loc ", l, ": empty top but underworld_sizes ", sizes, " (orphaned pieces)");
                ++failures;
            }
        } else {
            ++pieces;
            pieces += static_cast<int>(sizes);
            const u8 height = get_tile_height(top);
            if (sizes == 0 && height != 1) {
                MESSAGE("loc ", l, ": ground piece but height ", static_cast<int>(height));
                ++failures;
            }
            if (sizes >= 1 && height < 2) {
                MESSAGE("loc ", l, ": stack of ", static_cast<int>(sizes) + 1,
                        " but top height ", static_cast<int>(height),
                        " (move gen / parser will treat it as ground)");
                ++failures;
            }
        }
    }
    if (pieces != expected_pieces) {
        MESSAGE("piece count ", pieces, " expected ", expected_pieces);
        ++failures;
    }
    return failures;
}

uint64_t rng_state = 88172645463325252ull;
uint64_t xorshift() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

// Game-state comparison excluding derived caches (ispinned and the move/pinned
// stores are recomputed lazily and legitimately updated by evaluate_board
// during search, which takes a non-const Board& for that reason).
bool same_game_state(const Board& a, const Board& b) {
    return a.tiles == b.tiles && a.tile_locs == b.tile_locs &&
           a.just_moved_loc == b.just_moved_loc && a.current_color == b.current_color &&
           a.queen_placed == b.queen_placed && a.ply == b.ply && a.turn == b.turn &&
           a.gameover == b.gameover && a.victor == b.victor &&
           a.underworld == b.underworld && a.underworld_sizes == b.underworld_sizes &&
           a.placeable_tiles == b.placeable_tiles && a.pieces == b.pieces &&
           a.queen_pos_white == b.queen_pos_white && a.queen_pos_black == b.queen_pos_black &&
           a.hash == b.hash && a.location_hash == b.location_hash &&
           a.history == b.history && a.hash_history == b.hash_history;
}

// Pick an action with a strong bias toward climbing onto the TALLEST stack, so
// underworld depths grow fast and up to MAX_UNDERWORLD_DEPTH. Climbs onto an
// already-full stack are skipped: do_climb's bounds check rejects those (that
// guard is tested directly in deep_stack_test), and a rejected action would
// otherwise look like a failure here.
Action pick_stack_biased_action(const Board& board, const std::vector<Action>& actions) {
    const auto full = [&board](const Action& a) {
        return a.kind == ActionKind::CLIMB &&
               board.underworld_sizes[static_cast<usize>(a.to)] >=
                   static_cast<u8>(MAX_UNDERWORLD_DEPTH);
    };
    if ((xorshift() & 3) != 0) { // 75% of the time
        int best_sizes = -1;
        Action best = actions[0];
        for (const Action& a : actions) {
            if (a.kind != ActionKind::CLIMB || full(a)) {
                continue;
            }
            const int sizes = static_cast<int>(board.underworld_sizes[static_cast<usize>(a.to)]);
            if (sizes > best_sizes) {
                best_sizes = sizes;
                best = a;
            }
        }
        if (best_sizes >= 0) {
            return best;
        }
    }
    for (usize attempt = 0; attempt < actions.size(); ++attempt) {
        const Action& a = actions[static_cast<usize>(xorshift() % actions.size())];
        if (!full(a)) {
            return a;
        }
    }
    return actions[0];
}

// Reports which game-state fields differ between two boards (diagnostic).
void report_state_diff(const Board& a, const Board& b) {
    if (a.tiles != b.tiles) MESSAGE("  tiles differ");
    if (a.tile_locs != b.tile_locs) MESSAGE("  tile_locs differ");
    if (a.just_moved_loc != b.just_moved_loc)
        MESSAGE("  just_moved_loc ", a.just_moved_loc, " vs ", b.just_moved_loc);
    if (a.current_color != b.current_color) MESSAGE("  current_color differs");
    if (a.queen_placed != b.queen_placed) MESSAGE("  queen_placed differs");
    if (a.ply != b.ply) MESSAGE("  ply ", a.ply, " vs ", b.ply);
    if (a.turn != b.turn) MESSAGE("  turn differs");
    if (a.gameover != b.gameover) MESSAGE("  gameover differs");
    if (a.victor != b.victor) MESSAGE("  victor differs");
    if (a.underworld != b.underworld) MESSAGE("  underworld differs");
    if (a.underworld_sizes != b.underworld_sizes) MESSAGE("  underworld_sizes differ");
    if (a.placeable_tiles != b.placeable_tiles) MESSAGE("  placeable_tiles differ");
    if (a.pieces != b.pieces) MESSAGE("  pieces hexsets differ");
    if (a.queen_pos_white != b.queen_pos_white)
        MESSAGE("  queen_pos_white ", a.queen_pos_white, " vs ", b.queen_pos_white);
    if (a.queen_pos_black != b.queen_pos_black)
        MESSAGE("  queen_pos_black ", a.queen_pos_black, " vs ", b.queen_pos_black);
    if (a.hash != b.hash) MESSAGE("  hash differs");
    if (a.location_hash != b.location_hash) MESSAGE("  location_hash differs");
    if (a.history != b.history) MESSAGE("  history differs");
    if (a.hash_history != b.hash_history) MESSAGE("  hash_history differs");
}

int max_underworld_size(const Board& board) {
    int m = 0;
    for (int l = 0; l < GRID_SIZE; ++l) {
        m = std::max(m, static_cast<int>(board.underworld_sizes[static_cast<usize>(l)]));
    }
    return m;
}

} // namespace

// Diagnostic for owner-reported arenant errors ("invalidmove Illegal move" /
// "Cannot parse" during play): stress the exact pipeline the arenant uses --
// one board generates a movestring, a second identical board parses and applies
// it -- while stacks are driven deep, and check board invariants throughout.
TEST_CASE("Self-play games keep board invariants") {
    int total_failures = 0;
    int max_sizes_seen = 0;

    // Part 1: single-board invariant fuzz with stack bias.
    for (int g = 0; g < 40 && total_failures <= 20; ++g) {
        rng_state = 88172645463325252ull + static_cast<uint64_t>(g) * 2654435761u;
        auto board = std::make_unique<Board>(Variant::MLP);
        int placed = 0;
        for (int ply = 0; ply < 400 && !board->gameover; ++ply) {
            const std::vector<Action> actions = get_valid_actions(*board);
            if (actions.empty()) {
                break;
            }
            const Action a = pick_stack_biased_action(*board, actions);
            if (a.kind == ActionKind::PLACEMENT) {
                ++placed;
            }
            if (!board->do_action(a)) {
                MESSAGE("part 1 game ", g, " ply ", ply, ": do_action failed");
                ++total_failures;
                break;
            }
            max_sizes_seen = std::max(max_sizes_seen, max_underworld_size(*board));
            total_failures += check_board_invariants(*board, placed);
        }
    }
    MESSAGE("part 1 max underworld sizes seen: ", max_sizes_seen);
    CHECK(total_failures == 0);

    // Part 2: two-board movestring round-trip (the arenant pipeline).
    // Board A generates the movestring; board B parses and applies it.
    if (total_failures == 0) {
        int max_sizes_rt = 0;
        for (int g = 0; g < 40 && total_failures <= 20; ++g) {
            rng_state = 991 + static_cast<uint64_t>(g) * 7919u;
            auto board_a = std::make_unique<Board>(Variant::MLP);
            auto board_b = std::make_unique<Board>(Variant::MLP);
            int placed = 0;
            for (int ply = 0; ply < 400 && !board_a->gameover; ++ply) {
                const std::vector<Action> actions = get_valid_actions(*board_a);
                if (actions.empty()) {
                    break;
                }
                const Action a = pick_stack_biased_action(*board_a, actions);
                const std::string ms = move_string_from_action(*board_a, a);
                const auto parsed = action_from_move_string(*board_b, ms);
                if (!parsed.has_value()) {
                    MESSAGE("part 2 game ", g, " ply ", ply, ": Cannot parse '", ms, "'");
                    ++total_failures;
                    break;
                }
                if (parsed->kind != a.kind || parsed->from != a.from || parsed->to != a.to ||
                    parsed->tile != a.tile) {
                    MESSAGE("part 2 game ", g, " ply ", ply, ": movestring '", ms,
                            "' round-trips to a different action");
                    ++total_failures;
                    break;
                }
                if (a.kind == ActionKind::PLACEMENT) {
                    ++placed;
                }
                if (!board_a->do_action(a) || !board_b->do_action(*parsed)) {
                    MESSAGE("part 2 game ", g, " ply ", ply, ": do_action failed for '", ms, "'");
                    ++total_failures;
                    break;
                }
                max_sizes_rt = std::max(max_sizes_rt, max_underworld_size(*board_a));
                if (!same_game_state(*board_a, *board_b)) {
                    MESSAGE("part 2 game ", g, " ply ", ply,
                            ": boards diverged after movestring '", ms, "'");
                    ++total_failures;
                    break;
                }
                total_failures += check_board_invariants(*board_a, placed);
            }
        }
        MESSAGE("part 2 max underworld sizes seen: ", max_sizes_rt);
    }
    CHECK(total_failures == 0);

    // Part 3: search-driven games; the search must not modify the board.
    if (total_failures == 0) {
        int max_sizes_search = 0;
        for (int g = 0; g < 4; ++g) {
            rng_state = 12345 + static_cast<uint64_t>(g);
            auto board = std::make_unique<Board>(Variant::MLP);
            TranspositionTable TT(64);
            int placed = 0;
            for (int ply = 0; ply < 150 && !board->gameover; ++ply) {
                const auto before = std::make_unique<Board>(*board);
                const Action a = get_best_action(*board, 0.01f, TT);
                if (!same_game_state(*board, *before)) {
                    MESSAGE("part 3 game ", g, " ply ", ply, ": search modified the board!");
                    report_state_diff(*board, *before);
                    ++total_failures;
                    break;
                }
                if (a.kind == ActionKind::PLACEMENT) {
                    ++placed;
                }
                if (!board->do_action(a)) {
                    MESSAGE("part 3 game ", g, " ply ", ply, ": best action did not apply");
                    ++total_failures;
                    break;
                }
                max_sizes_search = std::max(max_sizes_search, max_underworld_size(*board));
                total_failures += check_board_invariants(*board, placed);
            }
        }
        MESSAGE("part 3 max underworld sizes seen: ", max_sizes_search);
    }
    CHECK(total_failures == 0);
}
