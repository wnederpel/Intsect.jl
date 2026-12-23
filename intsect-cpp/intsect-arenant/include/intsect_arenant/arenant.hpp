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
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace intsect::arenant {

struct EngineSpec {
    std::string name;
    std::vector<std::string> cmd; // command line to spawn
    std::string path_hint;        // used for the "nokamute" bestmove special case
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
    std::string error;          // valid when !ok
    int plies = 0;              // moves successfully applied to the tracked board
};

// One game in a faceoff's task list (see build_game_tasks).
struct GameTask {
    size_t position_index;        // 0-based index into the positions list
    int rep = 0;                  // 0-based rep index within the position
    bool engine1_is_white = true; // false: colors swapped (the rep's "Game 2")

    bool operator==(const GameTask&) const = default;
};

// The outcome of one played game plus its buffered output (parallel mode).
struct PerGameResult {
    MatchResult result;
    std::string log;
    bool done = false;
};

// Optional per-game output sink. Null (the default) keeps today's behavior:
// progress/debug lines go to std::cout, warnings to std::cerr. In parallel
// mode each game logs into its own buffer instead, printed when it finishes.
struct GameOutput {
    std::ostream* out = nullptr;
    std::ostream* err = nullptr;
};

// Per-game output format. Text (the default) keeps the classic human-readable
// progress + RESULTS blocks on stdout, byte-identical to before this option
// existed. Jsonl emits one JSON line per completed game on stdout (see
// JsonlGameRecord) and routes all human-readable output to stderr, so stdout
// is a clean machine-readable stream (used by the distributed arena master,
// which reads it over ssh).
enum class OutputFormat { Text, Jsonl };

struct ArenaOptions {
    bool debug = false;
    bool full_debug = false;
    double time_limit_s = 0.025;
    std::string engines_file = "./engines/engines.yaml";
    std::string positions_file = "./starting_positions.txt";
    std::string results_path; // empty: do not write a results file
    int max_positions = 300;  // Julia: positions[begin:300]
    int reps = 2;             // Julia: 1:2 games per color assignment
    int max_games = 0;        // 0 = no cap; otherwise stop after this many games
    int jobs = 4;             // parallel games per faceoff; 1 = sequential behavior
    OutputFormat format = OutputFormat::Text;
    int slice_index = 0; // --slice i/n: play positions with index % n == i
    int slice_count = 1; // 1/1 (the default) plays every position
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
// diag receives the occasional human-readable notice (default: std::cout).
std::optional<EngineSpec> parse_engine_entry(const std::string& entry,
                                             const std::string& engines_dir,
                                             std::ostream& diag = std::cout);

std::vector<EngineSpec> parse_engine_list(const std::vector<std::string>& entries,
                                          const std::string& engines_dir,
                                          std::ostream& diag = std::cout);

// Reads starting positions (one semicolon-separated move list per line).
std::vector<std::string> read_positions(const std::string& filepath);

// Formats the RESULTS block like the Julia format_results_block.
// Games and positions are shown as played/total. positions_played is the number
// of starting positions actually used (the Julia original printed the whole
// file's line count here, which was misleading). With --slice i/n the position
// numbers refer to the full positions file, so a sliced run can show e.g.
// "Positions played: 298/300" while playing every n-th position; the games
// played/total counts are always relative to the slice itself.
std::string format_results_block(const Results& results, size_t positions_played,
                                 size_t total_games, size_t total_positions,
                                 const std::string& engine1_name, const std::string& engine2_name,
                                 const std::vector<std::string>& errors_log);

// Formats a double the way Julia string interpolation prints a Float64
// (shortest round-trip, always with a decimal point: 1.0, 0.05).
std::string format_seconds(double value);

// ---- Slice selection (unit-testable, no processes) ----

// Parses a --slice value of the form "i/n" with 0 <= i < n and n >= 1.
// Returns false on malformed input; outputs are only written on success.
bool parse_slice_spec(const std::string& arg, int& slice_index, int& slice_count);

// Returns the 0-based indices into the full (already --max-positions-capped)
// positions list that slice i/n plays: strided selection, index % n == i.
// Slice 0/1 selects every index. Position numbers in progress output and the
// JSONL position_index field always refer to this full list, so games from
// different slices share one global identity.
std::vector<size_t> select_slice_indices(size_t n_positions, int slice_index, int slice_count);

// ---- Per-game JSONL output (unit-testable, no processes) ----

// One completed game, as streamed on stdout in --format jsonl mode. All
// indices are 0-based and refer to the full positions file / rep list, so a
// consumer can dedup games by (engine pairing, position_index, rep,
// engine1_is_white) regardless of completion order or which slice played them.
struct JsonlGameRecord {
    std::string ts;             // ISO 8601 UTC completion time, e.g. 2026-12-23T10:15:30Z
    std::string engine1;        // faceoff engine 1 name
    std::string engine2;        // faceoff engine 2 name
    size_t position_index = 0; // 0-based index into the full positions file
    int rep = 0;                // 0-based rep index within the position
    bool engine1_is_white = true;
    bool ok = false;
    std::string victor; // "white" | "black" | "draw" (winning color), "none" when !ok
    int plies = 0;
    std::string error; // empty when ok
};

// Escapes a string for embedding in a JSON string literal.
std::string json_escape(const std::string& s);

// Formats one JSONL line (no trailing newline) with a fixed field order.
std::string format_jsonl_game(const JsonlGameRecord& rec);

// Current UTC time as an ISO 8601 string ("%Y-%m-%dT%H:%M:%SZ").
std::string iso8601_now_utc();

// ---- Parallel game scheduling (unit-testable, no processes) ----

// Builds the full task list in the sequential iteration order: position-major,
// then rep, then game 1 (engine1 White) before game 2 (colors swapped).
// Count is n_positions * reps * 2.
std::vector<GameTask> build_game_tasks(size_t n_positions, int reps);

// Same as build_game_tasks, but over an explicit list of position indices
// (e.g. the output of select_slice_indices). The tasks' position_index is the
// given global index, so sliced runs keep a global game identity.
std::vector<GameTask> build_game_tasks_for(const std::vector<size_t>& position_indices,
                                           int reps);

// Merges completed per-game slots into the faceoff totals in task order, so a
// parallel run reports exactly the structure a sequential run would.
// positions_played becomes the highest 1-based position index with a
// completed game. Slots are only read; callers synchronize access.
void merge_game_slots(const std::vector<GameTask>& tasks, const std::vector<PerGameResult>& slots,
                      Results& results, std::vector<std::string>& errors_log,
                      size_t& positions_played);

// Worker-pool scheduler: `jobs` threads pull task indices from an atomic
// counter and call player(t) on each. max_games > 0 caps the number of started
// tasks via an atomic reservation made before the task fetch, so the cap is
// exact (no overshoot from in-flight games). The worker count is clamped to
// the hardware concurrency. Returns the number of tasks started.
size_t run_parallel_tasks(size_t n_tasks, int jobs, int max_games,
                          const std::function<void(size_t)>& player);

// ---- Process-driving logic ----

enum class ReadOkStatus { Ok, Timeout, Rejected };

// Reads engine output until the `ok` line. With fail_on_error, a leading
// `err`/`invalidmove` line is reported as Rejected once `ok` has been consumed,
// so the pipe stays in sync. error_out receives the offending line.
// io routes debug/warning output (default: std::cout / std::cerr).
ReadOkStatus read_until_ok(Process& proc, const std::string& engine_name, double timeout_s,
                           bool debug, const std::string& context, bool fail_on_error,
                           std::string& error_out, const GameOutput* io = nullptr);

// Reads until the `ok` line; the last non-empty line before it is the move.
std::string read_bestmove(Process& proc, const std::string& engine_name, double timeout_s,
                          bool debug, const GameOutput* io = nullptr);

// Spawns an engine and reads its greeting. Returns false on failure.
[[nodiscard]] bool spawn_and_greet(Process& proc, const EngineSpec& spec, bool debug,
                                   const GameOutput* io = nullptr);

void shutdown_engine(Process& proc, const std::string& engine_name, bool debug,
                     const GameOutput* io = nullptr);

// Plays one game. proc1/proc2 may be pre-spawned engines (owned by the caller);
// otherwise they are spawned here and shut down before returning.
// io routes all of the game's output (default: std::cout / std::cerr).
MatchResult play_one_match(const EngineSpec& engine1, const EngineSpec& engine2,
                           double time_limit_s, const std::string& starting_position, bool debug,
                           Process* proc1, Process* proc2, const GameOutput* io = nullptr);

// Plays both engines over all starting positions, each engine with both colors.
Results faceoff(const EngineSpec& engine1, const EngineSpec& engine2, const ArenaOptions& options);

// Reads the engines file and runs all faceoffs, mirroring run_arena.
void run_arena(const ArenaOptions& options);

} // namespace intsect::arenant
