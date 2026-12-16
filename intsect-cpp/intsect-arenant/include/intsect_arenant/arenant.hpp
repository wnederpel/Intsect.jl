#pragma once

// C++ port of the Julia arenant (src/arenant/arenant.jl).
//
// The arenant pits UHP engines against each other: it reads an engines file,
// spawns engine processes, plays full games over the Universal Hive Protocol,
// tracks the game state in-process with intsect-engine to detect the winner,
// and writes a RESULTS block per faceoff.
//
// Differences from the Julia original, by design:
// - Engines are always external binaries; the Julia "source" entry is skipped
//   with a warning (there is no in-process Julia engine anymore).
// - The entry "latest" resolves to the highest-version intsect-cli-*.exe
//   found in the engines directory (compared as dot-separated numbers).
// - read_until_ok treats a timeout during a fail_on_error command as a game
//   error instead of silently continuing out of sync.

#include "intsect/types.hpp"
#include "intsect_arenant/process.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace intsect::arenant {

struct EngineSpec {
    std::string name;
    std::vector<std::string> cmd; // command line to spawn
    std::string path_hint;         // used for the "nokamute" bestmove special case
};

struct Results {
    int engine1 = 0;
    int engine2 = 0;
    int draws = 0;
    int total_games = 0;
    int errors = 0;
};

struct MatchResult {
    bool ok = false;
    Color victor = Color::None; // valid when ok
    std::string error;         // valid when !ok
};

struct ArenaOptions {
    bool debug = false;
    bool full_debug = false;
    double time_limit_s = 0.05;
    std::string engines_file = "./engines/engines.yaml";
    std::string positions_file = "./starting_positions.txt";
    std::string results_path; // empty: do not write a results file
    int max_positions = 300; // Julia: positions[begin:300]
    int reps = 2;              // Julia: 1:2 games per color assignment
    int max_games = 0;         // 0 = no cap; otherwise stop after this many games
};

// ---- Pure helpers (unit-testable, no processes) ----

// Minimal YAML subset parser for the engines file: top-level `key:` lines with
// either an inline list (`[]` or `[a, b]`), a scalar, or following `- item`
// lines. `#` starts a comment.
std::map<std::string, std::vector<std::string>> parse_engines_yaml(const std::string& text);

// Compares dot-separated version strings ("1.10" > "1.9"). Returns <0, 0, >0.
int compare_versions(std::string_view a, std::string_view b);

// Returns the path of the highest-version intsect-cli-<version>[.exe] file directly
// inside engines_dir, or nullopt if there is none. Version must start with a digit.
std::optional<std::string> find_latest_engine(const std::string& engines_dir);

// Parses one engines-file entry into an EngineSpec, or nullopt to skip it.
// engines_dir is the directory that relative entries resolve against.
std::optional<EngineSpec> parse_engine_entry(const std::string& entry,
                                            const std::string& engines_dir);

std::vector<EngineSpec> parse_engine_list(const std::vector<std::string>& entries,
                                          const std::string& engines_dir);

// Reads starting positions (one semicolon-separated move list per line).
std::vector<std::string> read_positions(const std::string& filepath);

// Formats the RESULTS block like the Julia format_results_block.
// Games and positions are shown as played/total. positions_played is the number
// of starting positions actually used (the Julia original printed the whole
// file's line count here, which was misleading).
std::string format_results_block(const Results& results,
                                 size_t positions_played,
                                 size_t total_games,
                                 size_t total_positions,
                                 const std::string& engine1_name,
                                 const std::string& engine2_name,
                                 const std::vector<std::string>& errors_log);

// Formats a double the way Julia string interpolation prints a Float64
// (shortest round-trip, always with a decimal point: 1.0, 0.05).
std::string format_seconds(double value);

// ---- Process-driving logic ----

enum class ReadOkStatus { Ok, Timeout, Rejected };

// Reads engine output until the `ok` line. With fail_on_error, a leading
// `err`/`invalidmove` line is reported as Rejected once `ok` has been consumed,
// so the pipe stays in sync. error_out receives the offending line.
ReadOkStatus read_until_ok(Process& proc,
                           const std::string& engine_name,
                           double timeout_s,
                           bool debug,
                           const std::string& context,
                           bool fail_on_error,
                           std::string& error_out);

// Reads until the `ok` line; the last non-empty line before it is the move.
std::string read_bestmove(Process& proc,
                         const std::string& engine_name,
                         double timeout_s,
                         bool debug);

// Spawns an engine and reads its greeting. Returns false on failure.
[[nodiscard]] bool spawn_and_greet(Process& proc, const EngineSpec& spec, bool debug);

void shutdown_engine(Process& proc, const std::string& engine_name, bool debug);

// Plays one game. proc1/proc2 may be pre-spawned engines (owned by the caller);
// otherwise they are spawned here and shut down before returning.
MatchResult play_one_match(const EngineSpec& engine1,
                           const EngineSpec& engine2,
                           double time_limit_s,
                           const std::string& starting_position,
                           bool debug,
                           Process* proc1,
                           Process* proc2);

// Plays both engines over all starting positions, each engine with both colors.
Results faceoff(const EngineSpec& engine1,
                const EngineSpec& engine2,
                const ArenaOptions& options);

// Reads the engines file and runs all faceoffs, mirroring run_arena.
void run_arena(const ArenaOptions& options);

} // namespace intsect::arenant
