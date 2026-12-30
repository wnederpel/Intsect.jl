#include "intsect/board.hpp"
#include "intsect/game_string.hpp"
#include "intsect/move_generation.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace intsect;

namespace {

std::vector<std::string> split_string(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::string cur;
    for (const char c : s) {
        if (c == delim) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    return parts;
}

} // namespace

// With wB1 on top of wQ, the movestring "wB1 wQ-" (beetle moves east of the
// buried queen) must parse and be legal: the parser must resolve the buried
// queen's hex even though her tile_locs entry is UNDERGROUND.
TEST_CASE("Beetle on queen: movestring referencing the buried queen parses") {
    // Heap-allocated: Board is far too large for the stack.
    auto board_ptr = std::make_unique<Board>();
    Board& board = *board_ptr;
    const u8 wq = tile_from_info(Color::White, Bug::QUEEN, 0);
    const u8 wb1 = tile_from_info(Color::White, Bug::BEETLE, 0);

    CHECK(board.do_action(Action::make_placement(MID, wq)));
    CHECK(board.do_action(Action::make_pass())); // black (construction only)
    const int beetle_loc = apply_direction(MID, Direction::E);
    CHECK(board.do_action(Action::make_placement(beetle_loc, wb1)));
    CHECK(board.do_action(Action::make_pass())); // black
    CHECK(board.do_action(Action::make_climb(beetle_loc, MID)));
    CHECK(board.do_action(Action::make_pass())); // black -> white to move

    REQUIRE(get_tile_bug(board.get_tile_on_board(MID)) == Bug::BEETLE);
    REQUIRE(board.get_loc(wq) == UNDERGROUND); // queen is buried

    // "wB1 wQ-": beetle moves to the hex east of the (buried) queen.
    const auto parsed = action_from_move_string(board, "wB1 wQ-");
    REQUIRE(parsed.has_value());
    const int goal = apply_direction(MID, Direction::E);
    CHECK(*parsed == Action::make_climb(MID, goal));

    // ... and it must be a legal action for the side to move.
    const std::vector<Action> actions = get_valid_actions(board);
    CHECK(std::find(actions.begin(), actions.end(), *parsed) != actions.end());

    // The generator's own movestring for that move must round-trip too.
    const Action generated = Action::make_climb(MID, goal);
    const std::string s = move_string_from_action(board, generated);
    const auto reparsed = action_from_move_string(board, s);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == generated);
}

// Replay dataset games ply by ply: round-trip every valid action through
// movestring generation/parsing (generate -> parse must return the identical
// action) and check the dataset's own movestrings parse and apply. Skips when
// the dataset is not found.
TEST_CASE("Movestring round-trip fuzz over dataset games") {
    std::ifstream in("../../intsect-data/positions/dataset.csv");
    if (!in.good()) {
        WARN("dataset.csv not found, skipping round-trip fuzz");
        return;
    }

    std::string line;
    std::getline(in, line); // header

    int games_fully_ok = 0;
    int games_seen = 0;
    for (int g = 0; g < 100 && std::getline(in, line); ++g) {
        const auto q1 = line.find('"');
        const auto q2 = line.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) {
            continue;
        }
        const std::string gs = line.substr(q1 + 1, q2 - q1 - 1);
        const std::vector<std::string> parts = split_string(gs, ';');
        if (parts.size() < 4) {
            continue;
        }
        ++games_seen;

        // Heap-allocated: Board is far too large for the stack.
        auto board_ptr = std::make_unique<Board>(parse_game_type_string(parts[0]));
        Board& board = *board_ptr;
        bool game_ok = true;
        for (usize i = 3; i < parts.size() && game_ok; ++i) {
            // Round-trip every valid action at this ply.
            const std::vector<Action> actions = get_valid_actions(board);
            for (const Action& a : actions) {
                const std::string s = move_string_from_action(board, a);
                const auto parsed = action_from_move_string(board, s);
                if (!parsed.has_value()) {
                    INFO("game ", g, " ply ", i, ": generated movestring '", s,
                         "' does not parse");
                    CHECK(false);
                    game_ok = false;
                    break;
                }
                if (!(*parsed == a)) {
                    INFO("game ", g, " ply ", i, ": movestring '", s,
                         "' parses to a different action");
                    CHECK(false);
                    game_ok = false;
                    break;
                }
            }
            if (!game_ok) {
                break;
            }
            // Apply the dataset's own movestring.
            const auto action = action_from_move_string(board, parts[i]);
            if (!action.has_value()) {
                INFO("game ", g, " ply ", i, ": dataset movestring '", parts[i],
                     "' does not parse");
                CHECK(false);
                game_ok = false;
                break;
            }
            if (!board.do_action(*action)) {
                INFO("game ", g, " ply ", i, ": dataset move '", parts[i], "' is illegal");
                CHECK(false);
                game_ok = false;
                break;
            }
        }
        if (game_ok) {
            ++games_fully_ok;
        }
    }
    INFO("games seen: ", games_seen, ", fully ok: ", games_fully_ok);
    CHECK(games_seen >= 100);
    CHECK(games_fully_ok == games_seen);
}
