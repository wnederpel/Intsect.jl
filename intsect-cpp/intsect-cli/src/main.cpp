// Universal Hive Protocol engine front-end.
// https://github.com/jonthysell/Mzinga/wiki/UniversalHiveProtocol

#include "intsect/action.hpp"
#include "intsect/action_debug_string.hpp"
#include "intsect/board.hpp"
#include "intsect/board_visualization.hpp"
#include "intsect/game_string.hpp"
#include "intsect/lmr_experiment.hpp"
#include "intsect/move_generation.hpp"
#include "intsect/perft.hpp"
#include "intsect/search.hpp"
#include "intsect/transposition_table.hpp"
#include "intsect/types.hpp"
#include "intsect/version.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <optional>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using intsect::Action;
using intsect::Board;
using intsect::Variant;

// ---- Engine state ----

struct EngineState {
    std::optional<Board> board; // nullopt until newgame is called
    intsect::TranspositionTable transposition_table{512};
    Variant variant = Variant::MLP;
    std::vector<std::string> move_history;

    void reset(Variant v = Variant::MLP) {
        variant = v;
        board.emplace(v);
        move_history.clear();
        transposition_table.clear();
    }

    [[nodiscard]] bool has_game() const noexcept {
        return board.has_value();
    }

    [[nodiscard]] std::string game_string() const {
        return intsect::build_game_string(*board, move_history, variant);
    }
};

// ---- Board visualization ----

void show_board(const EngineState& state) {
    std::cout << "----------------------------------\n";
    std::cout << state.game_string() << '\n';
    std::cout << "----------------------------------\n";
    intsect::print_board_visual(*state.board);
    std::cout << "----------------------------------\n";
}

// ---- UHP command handlers ----

void cmd_info() {
    std::cout << "id " << intsect::version() << '\n';
    // TEMPORARY experiment instrumentation: show the selected LMR variant.
    std::cout << "id lmr-variant "
              << intsect::lmr_experiment::variant_name(intsect::lmr_experiment::selected_variant())
              << '\n';
    std::cout << "Mosquito;Ladybug;Pillbug\n";
    std::cout << "ok\n";
}

void cmd_newgame(EngineState& state, const std::string& param) {
    if (param.empty()) {
        state.reset(Variant::Base);
        std::cout << state.game_string() << '\n';
        std::cout << "ok\n";
        return;
    }

    if (param.find(';') == std::string::npos) {
        // GameTypeString only (e.g. "Base+MLP").
        state.reset(intsect::parse_game_type_string(param));
        std::cout << state.game_string() << '\n';
        std::cout << "ok\n";
        return;
    }

    // Full GameString: split on ';', parse variant, skip state/turn, replay
    // moves.
    std::vector<std::string> parts;
    {
        std::istringstream iss(param);
        std::string token;
        while (std::getline(iss, token, ';'))
            parts.push_back(token);
    }

    if (parts.size() < 3) {
        std::cout << "err Invalid GameString\n";
        std::cout << "ok\n";
        return;
    }

    state.reset(intsect::parse_game_type_string(parts[0]));

    // Apply moves from the game string to the board.
    for (size_t i = 3; i < parts.size(); ++i) {
        const auto action = intsect::action_from_move_string(*state.board, parts[i]);
        if (!action.has_value()) {
            std::cout << "err Cannot parse move: " << parts[i] << '\n';
            std::cout << "ok\n";
            return;
        }
        std::cout << "applying move " << std::left << std::setw(8) << parts[i] << std::right << ": "
                  << intsect::action_debug_string(*action) << "\n";
        if (!state.board->do_action(*action)) {
            std::cout << "err Cannot apply move: " << parts[i] << '\n';
            std::cout << "ok\n";
            return;
        }
        state.move_history.push_back(parts[i]);
    }

    std::cout << state.game_string() << '\n';
    std::cout << "ok\n";
}

void cmd_play(EngineState& state, const std::string& move_str) {
    if (!state.has_game()) {
        std::cout << "err No game in progress. Use newgame first.\n";
        std::cout << "ok\n";
        return;
    }
    if (move_str.empty()) {
        std::cout << "err Missing MoveString\n";
        std::cout << "ok\n";
        return;
    }

    const auto action = intsect::action_from_move_string(*state.board, move_str);
    if (!action.has_value()) {
        std::cout << "invalidmove Cannot parse: " << move_str << '\n';
        std::cout << "ok\n";
        return;
    }
    std::vector<Action> actions = intsect::get_valid_actions(state.board.value());
    if (std::find(actions.begin(), actions.end(), action) == actions.end()) {
        std::cout << "invalidmove Illegal move: " << move_str << '\n';
        std::cout << "ok\n";
        return;
    }
    if (!state.board->do_action(*action)) {
        std::cout << "invalidmove Illegal move: " << move_str << '\n';
        std::cout << "ok\n";
        return;
    }
    state.move_history.push_back(move_str);
    std::cout << state.game_string() << '\n';
    std::cout << "ok\n";
}

void cmd_perft(EngineState& state, int depth) {
    perft_with_output(state.board.value(), depth);
    std::cout << "ok\n";
}

void cmd_bestmove(EngineState& state, float time_limit_s) {
    Action action = get_best_action(state.board.value(), time_limit_s, state.transposition_table);
#if defined(INTSECT_VALIDATE_BESTMOVE)
    const std::vector<Action> valid_actions = intsect::get_valid_actions(*state.board);
    if (std::find(valid_actions.begin(), valid_actions.end(), action) == valid_actions.end()) {
        spdlog::critical("Search returned an invalid action");
        std::abort();
    }
#endif
    std::string action_string = intsect::move_string_from_action(state.board.value(), action);
    std::cout << action_string << "\n";
    std::cout << "ok\n";
}

void cmd_undo(EngineState& state, int count) {
    if (!state.has_game()) {
        std::cout << "err No game in progress. Use newgame first.\n";
        std::cout << "ok\n";
        return;
    }
    for (int i = 0; i < count; ++i) {
        if (!state.board->undo()) {
            std::cout << "err Nothing left to undo\n";
            std::cout << "ok\n";
            return;
        }
        if (!state.move_history.empty())
            state.move_history.pop_back();
    }
    std::cout << state.game_string() << '\n';
    std::cout << "ok\n";
}

void cmd_validmoves(EngineState& state) {
    std::vector<Action> actions = get_valid_actions(*state.board);
    bool first = true;
    for (const Action& action : actions) {
        if (!first)
            std::cout << ';';
        std::cout << move_string_from_action(*state.board, action);
        first = false;
    }
    std::cout << '\n';
    std::cout << "ok\n";
}

bool require_game(const EngineState& state) {
    if (!state.has_game()) {
        std::cout << "err No game in progress. Use newgame first.\n";
        std::cout << "ok\n";
        return false;
    }
    return true;
}

[[nodiscard]] std::string trim_copy(std::string s) {
    const std::string_view whitespace = " \t\n\r";
    const size_t first = s.find_first_not_of(whitespace);
    if (first == std::string::npos) {
        return "";
    }
    const size_t last = s.find_last_not_of(whitespace);
    return s.substr(first, last - first + 1u);
}

[[nodiscard]] std::optional<float> parse_time_limit(std::string_view value) {
    try {
        const size_t first_colon = value.find(':');
        if (first_colon == std::string_view::npos) {
            size_t parsed = 0;
            const double seconds = std::stod(std::string(value), &parsed);
            if (parsed != value.size() || !std::isfinite(seconds) || seconds <= 0.0) {
                return std::nullopt;
            }
            const float result = static_cast<float>(seconds);
            return std::isfinite(result) ? std::optional<float>(result) : std::nullopt;
        }

        const size_t second_colon = value.find(':', first_colon + 1u);
        if (second_colon == std::string_view::npos) {
            return std::nullopt;
        }

        size_t parsed = 0;
        const unsigned long hours = std::stoul(std::string(value.substr(0, first_colon)), &parsed);
        if (parsed != first_colon) {
            return std::nullopt;
        }

        const std::string_view minute_text =
            value.substr(first_colon + 1u, second_colon - first_colon - 1u);
        const unsigned long minutes = std::stoul(std::string(minute_text), &parsed);
        if (parsed != minute_text.size() || minutes >= 60u) {
            return std::nullopt;
        }

        const std::string_view second_text = value.substr(second_colon + 1u);
        const double seconds = std::stod(std::string(second_text), &parsed);
        if (parsed != second_text.size() || !std::isfinite(seconds) || seconds < 0.0 ||
            seconds >= 60.0) {
            return std::nullopt;
        }

        const double total_seconds =
            static_cast<double>(hours) * 3600.0 + static_cast<double>(minutes) * 60.0 + seconds;
        if (total_seconds <= 0.0 || !std::isfinite(total_seconds)) {
            return std::nullopt;
        }
        const float result = static_cast<float>(total_seconds);
        return std::isfinite(result) ? std::optional<float>(result) : std::nullopt;
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

// Returns false if command requests program termination.
bool execute_command_line(EngineState& state, const std::string& raw_line) {
    std::string line = raw_line;
    // Strip trailing carriage return (Windows line endings).
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    if (line.empty())
        return true;

    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;

    std::string rest;
    std::getline(iss >> std::ws, rest);

    if (cmd == "info") {
        cmd_info();
    } else if (cmd == "newgame") {
        cmd_newgame(state, rest);
    } else if (cmd == "play") {
        cmd_play(state, rest);
    } else if (cmd == "pass") {
        // "pass" is shorthand for "play pass".
        cmd_play(state, "pass");
    } else if (cmd == "validmoves") {
        if (require_game(state)) {
            cmd_validmoves(state);
        }
    } else if (cmd == "perft") {
        if (require_game(state)) {
            int count = 4;
            if (!rest.empty()) {
                // Parse the depth parameter from the command arguments.
                // n_iss creates a new stream from rest to extract the depth value.
                std::istringstream n_iss(rest);
                if (!(n_iss >> count) || count < 1)
                    count = 1;
            }
            cmd_perft(state, count);
        }
    } else if (cmd == "bestmove") {
        if (require_game(state)) {
            float time_limit_s = 1.0F;
            if (!rest.empty()) {
                std::string time_argument = rest;
                std::istringstream time_iss(rest);
                std::string time_keyword;
                time_iss >> time_keyword;
                if (time_keyword == "time") {
                    std::getline(time_iss >> std::ws, time_argument);
                }

                const auto parsed_time_limit = parse_time_limit(time_argument);
                if (!parsed_time_limit.has_value()) {
                    std::cout << "err Invalid time limit: " << rest << '\n';
                    std::cout << "ok\n";
                    return true;
                }
                time_limit_s = *parsed_time_limit;
            }
            cmd_bestmove(state, time_limit_s);
        }
    } else if (cmd == "undo") {
        int count = 1;
        if (!rest.empty()) {
            std::istringstream n_iss(rest);
            if (!(n_iss >> count) || count < 1)
                count = 1;
        }
        cmd_undo(state, count);
    } else if (cmd == "options") {
        // No configurable options yet.
        std::cout << "ok\n";
    } else if (cmd == "show") {
        if (require_game(state)) {
            show_board(state);
            std::cout << "ok\n";
        }
    } else if (cmd == "quit" || cmd == "exit") {
        return false;
    } else {
        std::cout << "err Invalid command: " << cmd
                  << ". Valid: info newgame play pass validmoves perft bestmove undo "
                     "options show quit exit\n";
        std::cout << "ok\n";
    }

    return true;
}

// Returns false if a command in the list requests program termination.
bool execute_command_list(EngineState& state, const std::string& input) {
    const std::string trimmed_input = trim_copy(input);
    if (trimmed_input.empty()) {
        return true;
    }

    std::istringstream cmd_stream(trimmed_input);
    std::string cmd_line;
    while (std::getline(cmd_stream, cmd_line, ',')) {
        const std::string trimmed = trim_copy(cmd_line);
        if (trimmed.empty()) {
            continue;
        }
        if (trimmed_input.find(',') != std::string::npos) {
            std::cout << trimmed << "\n";
        }
        if (!execute_command_line(state, trimmed)) {
            return false;
        }
    }

    return true;
}

} // namespace

int main(int argc, char** argv) {
#if SPDLOG_ACTIVE_LEVEL == SPDLOG_LEVEL_TRACE
    spdlog::set_level(spdlog::level::trace);
#endif

    EngineState state; // no active game until newgame is called

    // UHP: print info automatically on startup so the viewer knows the engine
    // is ready.
    cmd_info();

    if (argc > 1) {
        std::string joined_commands;
        for (int i = 1; i < argc; ++i) {
            if (!joined_commands.empty()) {
                joined_commands.push_back(' ');
            }
            joined_commands += argv[i];
        }

        execute_command_list(state, joined_commands);
        return 0;
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!execute_command_list(state, line)) {
            break;
        }
    }

    return 0;
}
