// C++ port of the Julia arenant (src/arenant/arenant.jl). See arenant.hpp for
// the deliberate differences (binary engines only, "latest" entry, timeouts on
// fail_on_error commands are game errors).

#include "intsect_arenant/arenant.hpp"

#include "intsect/board.hpp"
#include "intsect/game_string.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace intsect::arenant {

namespace {

std::string strip(const std::string& s) {
    const std::string_view ws = " \t\n\r";
    const size_t first = s.find_first_not_of(ws);
    if (first == std::string::npos)
        return {};
    const size_t last = s.find_last_not_of(ws);
    return s.substr(first, last - first + 1);
}

std::string to_lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

std::vector<std::string> split_on(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::istringstream iss(s);
    std::string token;
    while (std::getline(iss, token, delim))
        parts.push_back(token);
    return parts;
}

std::string unquote(std::string s) {
    s = strip(s);
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
        return s.substr(1, s.size() - 2);
    return s;
}

std::string remove_extension_exe(const std::string& filename) {
    if (filename.size() > 4 && to_lower(filename.substr(filename.size() - 4)) == ".exe")
        return filename.substr(0, filename.size() - 4);
    return filename;
}

bool is_directory(const std::string& p) {
    std::error_code ec;
    return std::filesystem::is_directory(std::filesystem::path(p), ec);
}

bool is_file(const std::string& p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::path(p), ec);
}

std::string normalize_path(const std::string& p) {
    return std::filesystem::path(p).lexically_normal().string();
}

double elapsed_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// Output streams for a game: the per-game sink when set, else the global ones.
std::ostream& out_stream(const GameOutput* io) {
    return (io != nullptr && io->out != nullptr) ? *io->out : std::cout;
}

std::ostream& err_stream(const GameOutput* io) {
    return (io != nullptr && io->err != nullptr) ? *io->err : std::cerr;
}

// Human-readable output stream for the arena's own progress/report lines.
// Text mode (the default) keeps everything on stdout, byte-identical to before
// --format existed; jsonl mode moves it to stderr so stdout stays a clean
// JSONL stream for the distributed arena master.
std::ostream& human_out(const ArenaOptions& options) {
    return options.format == OutputFormat::Jsonl ? std::cerr : std::cout;
}

// Emits one JSONL line for a completed game on stdout (jsonl mode only).
// Callers serialize concurrent emitters (the parallel player holds io_mutex).
void emit_jsonl_game(const ArenaOptions& options, const std::string& engine1_name,
                     const std::string& engine2_name, size_t position_index, int rep,
                     bool engine1_is_white, const MatchResult& result) {
    if (options.format != OutputFormat::Jsonl)
        return;
    JsonlGameRecord rec;
    rec.ts = iso8601_now_utc();
    rec.engine1 = engine1_name;
    rec.engine2 = engine2_name;
    rec.position_index = position_index;
    rec.rep = rep;
    rec.engine1_is_white = engine1_is_white;
    rec.ok = result.ok;
    rec.plies = result.plies;
    if (!result.ok) {
        rec.victor = "none";
        rec.error = result.error;
    } else {
        switch (result.victor) {
            case Color::White:
                rec.victor = "white";
                break;
            case Color::Black:
                rec.victor = "black";
                break;
            case Color::Draw:
                rec.victor = "draw";
                break;
            case Color::None:
                rec.victor = "none";
                break;
        }
    }
    std::cout << format_jsonl_game(rec) << '\n' << std::flush;
}

// The errors-log label of a task, matching the sequential faceoff's messages.
std::string game_label(const GameTask& task) {
    return "Position " + std::to_string(task.position_index + 1) + ", " +
           (task.engine1_is_white ? "Game 1 (Engine1 White)" : "Game 2 (Engine2 White)");
}

// Julia's round(x, digits=1) (half to even) followed by string interpolation.
std::string percent(int part, int total) {
    const double x = static_cast<double>(part) * 100.0 / static_cast<double>(total);
    const double rounded = std::nearbyint(x * 10.0) / 10.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", rounded);
    return buf;
}

} // namespace

// ---- Pure helpers ----

std::map<std::string, std::vector<std::string>> parse_engines_yaml(const std::string& text) {
    std::map<std::string, std::vector<std::string>> out;
    std::string current_key;
    for (const std::string& raw_line : split_on(text, '\n')) {
        // Strip comments: the engines file never uses '#' inside values.
        std::string line = raw_line;
        const size_t hash = line.find('#');
        if (hash != std::string::npos)
            line = line.substr(0, hash);
        line = strip(line);
        if (line.empty())
            continue;
        if (line.front() == '-') {
            if (!current_key.empty())
                out[current_key].push_back(unquote(strip(line.substr(1))));
            continue;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        current_key = strip(line.substr(0, colon));
        const std::string rest = strip(line.substr(colon + 1));
        if (rest.empty()) {
            out[current_key]; // ensure the key exists; items may follow
        } else if (rest == "[]") {
            out[current_key] = {};
        } else if (rest.front() == '[' && rest.back() == ']') {
            std::vector<std::string> items;
            for (const std::string& item : split_on(rest.substr(1, rest.size() - 2), ',')) {
                const std::string v = unquote(item);
                if (!v.empty())
                    items.push_back(v);
            }
            out[current_key] = items;
        } else {
            out[current_key] = {unquote(rest)};
        }
    }
    return out;
}

int compare_versions(std::string_view a, std::string_view b) {
    const std::vector<std::string> pa = split_on(std::string(a), '.');
    const std::vector<std::string> pb = split_on(std::string(b), '.');
    const size_t n = std::max(pa.size(), pb.size());
    for (size_t i = 0; i < n; ++i) {
        const std::string sa = i < pa.size() ? pa[i] : "0";
        const std::string sb = i < pb.size() ? pb[i] : "0";
        // Leading digits form the numeric part; the rest is a lexical suffix.
        size_t da = 0, db = 0;
        while (da < sa.size() && std::isdigit(static_cast<unsigned char>(sa[da])))
            ++da;
        while (db < sb.size() && std::isdigit(static_cast<unsigned char>(sb[db])))
            ++db;
        if (da != db)
            return da < db ? -1 : 1;
        if (da > 0 && sa.substr(0, da) != sb.substr(0, db))
            return sa.substr(0, da) < sb.substr(0, db) ? -1 : 1;
        const std::string ra = sa.substr(da);
        const std::string rb = sb.substr(db);
        if (ra != rb)
            return ra < rb ? -1 : 1;
    }
    return 0;
}

std::optional<std::string> find_latest_engine(const std::string& engines_dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::path(engines_dir), ec))
        return std::nullopt;
    std::optional<std::string> best;
    std::string best_version;
    constexpr std::string_view prefix = "intsect-cli-";
    for (const auto& entry : std::filesystem::directory_iterator(engines_dir, ec)) {
        if (!entry.is_regular_file())
            continue;
        if (to_lower(entry.path().filename().string()).find("test") != std::string::npos)
            continue;
        const std::string filename = entry.path().filename().string();
        if (!starts_with(filename, std::string(prefix)))
            continue;
        std::string version = filename.substr(prefix.size());
        if (version.size() > 4 && to_lower(version.substr(version.size() - 4)) == ".exe")
            version = version.substr(0, version.size() - 4);
        if (version.empty() || !std::isdigit(static_cast<unsigned char>(version.front())))
            continue;
        if (!best.has_value() || compare_versions(version, best_version) > 0) {
            best = entry.path().string();
            best_version = version;
        }
    }
    return best;
}

std::optional<EngineSpec> parse_engine_entry(const std::string& entry_raw,
                                             const std::string& engines_dir,
                                             std::ostream& diag) {
    const std::string entry = strip(entry_raw);
    if (entry.empty())
        return std::nullopt;

    if (entry == "source") {
        std::cerr
            << "Warning: skipping 'source' entry; the C++ arenant only runs engine binaries\n";
        return std::nullopt;
    }

    if (entry == "latest") {
        const auto path = find_latest_engine(engines_dir);
        if (!path.has_value()) {
            std::cerr << "Warning: no intsect-cli-<version> engine found in " << engines_dir
                      << "; skipping 'latest' entry\n";
            return std::nullopt;
        }
        const std::string name =
            remove_extension_exe(std::filesystem::path(*path).filename().string());
        return EngineSpec{name, {*path}, *path};
    }

    const std::vector<std::string> parts = split_on(entry, ' ');
    if (!parts.empty() && parts[0] == "intsect" && parts.size() >= 2) {
        // "intsect <folder>": a JuliaC bundle with bin/intsect.exe, run via intsect.bat.
        std::string folder = strip(entry.substr(entry.find(' ') + 1));
        const std::filesystem::path folder_path = std::filesystem::path(folder).is_absolute()
                                                      ? std::filesystem::path(folder)
                                                      : std::filesystem::path(engines_dir) / folder;
        const std::string folder_str = normalize_path(folder_path.string());
        const std::string exe_path = (folder_path / "bin" / "intsect.exe").string();
        if (!is_directory(folder_str) || !is_file(exe_path)) {
            std::cerr << "Warning: skipping intsect entry; folder or exe missing: " << folder_str
                      << '\n';
            return std::nullopt;
        }
        const std::string bat_path =
            normalize_path((std::filesystem::path(engines_dir) / "intsect.bat").string());
        std::vector<std::string> cmd;
#ifdef _WIN32
        if (is_file(bat_path))
            cmd = {"cmd.exe", "/c", bat_path, folder_str};
        else
            cmd = {exe_path};
#else
        cmd = {exe_path};
#endif
        diag << "running " << exe_path << '\n';
        const std::string name = "intsect-" + folder_path.filename().string();
        return EngineSpec{name, cmd, exe_path};
    }

    const std::filesystem::path p = std::filesystem::path(entry);
    const std::string path =
        normalize_path((p.is_absolute() ? p : std::filesystem::path(engines_dir) / p).string());
    const std::string name = remove_extension_exe(std::filesystem::path(path).filename().string());
    return EngineSpec{name, {path}, path};
}

std::vector<EngineSpec> parse_engine_list(const std::vector<std::string>& entries,
                                          const std::string& engines_dir,
                                          std::ostream& diag) {
    std::vector<EngineSpec> specs;
    for (const std::string& entry : entries) {
        auto spec = parse_engine_entry(entry, engines_dir, diag);
        if (spec.has_value())
            specs.push_back(std::move(*spec));
    }
    return specs;
}

std::vector<std::string> read_positions(const std::string& filepath) {
    std::vector<std::string> positions;
    std::ifstream in(filepath);
    if (!in) {
        std::cerr << "Warning: position file not found: " << filepath << '\n';
        return positions;
    }
    std::string line;
    while (std::getline(in, line)) {
        line = strip(line);
        if (!line.empty())
            positions.push_back(line);
    }
    return positions;
}

std::string format_results_block(const Results& results, size_t positions_played,
                                 size_t total_games, size_t total_positions,
                                 const std::string& engine1_name, const std::string& engine2_name,
                                 const std::vector<std::string>& errors_log) {
    std::ostringstream io;
    const std::string bar(70, '=');
    io << "\n" << bar << "\n";
    io << "RESULTS " << engine1_name << " vs " << engine2_name << "\n";
    io << bar << "\n";
    io << "Games played: " << results.total_games << "/" << total_games << "\n";
    io << "Positions played: " << positions_played << "/" << total_positions << "\n";
    io << "Errors encountered: " << results.errors << "\n";
    io << "\n";
    if (results.total_games > 0) {
        io << engine1_name << ":\n";
        io << "  Wins: " << results.engine1 << " / " << results.total_games << " ("
           << percent(results.engine1, results.total_games) << "%)\n\n";
        io << engine2_name << ":\n";
        io << "  Wins: " << results.engine2 << " / " << results.total_games << " ("
           << percent(results.engine2, results.total_games) << "%)\n\n";
        io << "Draws: " << results.draws << " / " << results.total_games << " ("
           << percent(results.draws, results.total_games) << "%)\n";
    } else {
        io << "No games completed successfully\n";
    }
    if (!errors_log.empty()) {
        io << "\nERRORS LOG\n";
        for (const std::string& msg : errors_log)
            io << msg << "\n";
    }
    io << bar << "\n";
    return io.str();
}

std::string format_seconds(double value) {
    // Shortest representation that round-trips, like Julia's Float64 printing.
    std::string s;
    for (int prec = 1; prec <= 17; ++prec) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.*g", prec, value);
        if (std::strtod(buf, nullptr) == value) {
            s = buf;
            break;
        }
    }
    if (s.empty())
        s = "0";
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
        s.find('n') == std::string::npos && s.find('i') == std::string::npos)
        s += ".0";
    return s;
}

// ---- Slice selection ----

bool parse_slice_spec(const std::string& arg, int& slice_index, int& slice_count) {
    const size_t slash = arg.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= arg.size())
        return false;
    if (arg.find('/', slash + 1) != std::string::npos)
        return false;
    int i = 0;
    int n = 0;
    const char* const begin = arg.data();
    const auto [ptr_i, ec_i] = std::from_chars(begin, begin + slash, i);
    const auto [ptr_n, ec_n] = std::from_chars(begin + slash + 1, begin + arg.size(), n);
    if (ec_i != std::errc() || ptr_i != begin + slash || ec_n != std::errc() ||
        ptr_n != begin + arg.size())
        return false;
    if (n < 1 || i < 0 || i >= n)
        return false;
    slice_index = i;
    slice_count = n;
    return true;
}

std::vector<size_t> select_slice_indices(size_t n_positions, int slice_index, int slice_count) {
    std::vector<size_t> indices;
    if (slice_count <= 1) {
        indices.resize(n_positions);
        for (size_t i = 0; i < n_positions; ++i)
            indices[i] = i;
        return indices;
    }
    for (size_t i = 0; i < n_positions; ++i) {
        if (static_cast<int>(i % static_cast<size_t>(slice_count)) == slice_index)
            indices.push_back(i);
    }
    return indices;
}

// ---- Per-game JSONL output ----

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (const char c : s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<int>(c));
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string format_jsonl_game(const JsonlGameRecord& rec) {
    std::ostringstream io;
    io << "{\"ts\":\"" << json_escape(rec.ts) << "\",\"engine1\":\"" << json_escape(rec.engine1)
       << "\",\"engine2\":\"" << json_escape(rec.engine2)
       << "\",\"position_index\":" << rec.position_index << ",\"rep\":" << rec.rep
       << ",\"engine1_is_white\":" << (rec.engine1_is_white ? "true" : "false")
       << ",\"ok\":" << (rec.ok ? "true" : "false") << ",\"victor\":\"" << rec.victor
       << "\",\"plies\":" << rec.plies << ",\"error\":\"" << json_escape(rec.error) << "\"}";
    return io.str();
}

std::string iso8601_now_utc() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

// ---- Parallel game scheduling ----

std::vector<GameTask> build_game_tasks_for(const std::vector<size_t>& position_indices,
                                           int reps) {
    std::vector<GameTask> tasks;
    if (reps <= 0)
        return tasks;
    tasks.reserve(position_indices.size() * static_cast<size_t>(reps) * 2);
    for (const size_t position_index : position_indices) {
        for (int rep = 0; rep < reps; ++rep) {
            tasks.push_back(GameTask{position_index, rep, true});
            tasks.push_back(GameTask{position_index, rep, false});
        }
    }
    return tasks;
}

std::vector<GameTask> build_game_tasks(size_t n_positions, int reps) {
    std::vector<size_t> indices(n_positions);
    for (size_t i = 0; i < n_positions; ++i)
        indices[i] = i;
    return build_game_tasks_for(indices, reps);
}

void merge_game_slots(const std::vector<GameTask>& tasks,
                      const std::vector<PerGameResult>& slots,
                      Results& results,
                      std::vector<std::string>& errors_log,
                      size_t& positions_played) {
    const size_t count = std::min(tasks.size(), slots.size());
    for (size_t t = 0; t < count; ++t) {
        if (!slots[t].done)
            continue;
        const GameTask& task = tasks[t];
        positions_played = std::max(positions_played, task.position_index + 1);
        const MatchResult& r = slots[t].result;
        if (!r.ok) {
            ++results.errors;
            errors_log.push_back(game_label(task) + ": " + r.error);
            continue;
        }
        if (r.victor == Color::White || r.victor == Color::Black) {
            // play_one_match reports the victor from White's perspective; map
            // it back to engine1/engine2 via the task's color assignment.
            const bool white_won = r.victor == Color::White;
            if (white_won == task.engine1_is_white)
                ++results.engine1;
            else
                ++results.engine2;
        } else {
            ++results.draws;
        }
        ++results.total_games;
    }
}

size_t run_parallel_tasks(size_t n_tasks, int jobs, int max_games,
                          const std::function<void(size_t)>& player) {
    std::atomic<size_t> next_task{0};
    std::atomic<size_t> attempted{0};
    std::atomic<size_t> started{0};

    int workers = std::max(1, jobs);
    const unsigned hw = std::thread::hardware_concurrency();
    if (hw > 0)
        workers = std::min(workers, static_cast<int>(hw));

    auto worker = [&]() {
        while (true) {
            // Reserve an attempt before fetching the task so the --max-games
            // cap counts attempted games exactly, with no overshoot from
            // in-flight games.
            if (max_games > 0 &&
                attempted.fetch_add(1, std::memory_order_relaxed) >=
                    static_cast<size_t>(max_games))
                break;
            const size_t t = next_task.fetch_add(1, std::memory_order_relaxed);
            if (t >= n_tasks)
                break;
            started.fetch_add(1, std::memory_order_relaxed);
            player(t);
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(workers - 1));
    for (int i = 1; i < workers; ++i)
        threads.emplace_back(worker);
    worker(); // the calling thread is worker 0
    for (std::thread& th : threads)
        th.join();
    return started.load(std::memory_order_relaxed);
}

// ---- Process-driving logic ----

ReadOkStatus read_until_ok(Process& proc, const std::string& engine_name, double timeout_s,
                           bool debug, const std::string& context, bool fail_on_error,
                           std::string& error_out, const GameOutput* io) {
    const auto start = std::chrono::steady_clock::now();
    std::string last_line;
    std::string error_line;
    std::string line;
    while (elapsed_since(start) < timeout_s) {
        if (proc.has_exited())
            break;
        const double remaining = timeout_s - elapsed_since(start);
        if (!proc.read_line(line, remaining))
            break;
        if (debug)
            out_stream(io) << "[DEBUG] " << engine_name << " " << context << ": " << line << '\n';
        last_line = line;
        if (fail_on_error && error_line.empty() &&
            (starts_with(line, "invalidmove") || starts_with(line, "err")))
            error_line = line;
        if (starts_with(line, "ok")) {
            if (debug)
                out_stream(io) << "[DEBUG] time " << context << " = " << elapsed_since(start) << '\n';
            if (!error_line.empty()) {
                error_out = error_line;
                return ReadOkStatus::Rejected;
            }
            return ReadOkStatus::Ok;
        }
    }
    err_stream(io) << "Warning: Timeout waiting for ok " << engine_name << " " << context << " "
                   << last_line << '\n';
    return ReadOkStatus::Timeout;
}

std::string read_bestmove(Process& proc, const std::string& engine_name, double timeout_s,
                          bool debug, const GameOutput* io) {
    const auto start = std::chrono::steady_clock::now();
    std::string best_move;
    std::string last_line;
    std::string line;
    while (elapsed_since(start) < timeout_s) {
        if (proc.has_exited())
            break;
        const double remaining = timeout_s - elapsed_since(start);
        if (!proc.read_line(line, remaining))
            break;
        if (debug)
            out_stream(io) << "[DEBUG] " << engine_name << " response: " << line << '\n';
        last_line = line;
        if (starts_with(line, "ok")) {
            if (debug)
                out_stream(io) << "[DEBUG] time reading best move = " << elapsed_since(start) << '\n';
            return best_move;
        }
        if (!line.empty())
            best_move = line;
    }
    err_stream(io) << "Warning: Timeout waiting for bestmove " << engine_name << " " << last_line
                   << '\n';
    return best_move;
}

bool spawn_and_greet(Process& proc, const EngineSpec& spec, bool debug, const GameOutput* io) {
    if (!proc.spawn(spec.cmd))
        return false;
    if (debug)
        out_stream(io) << "[DEBUG] Reading greeting from " << spec.name << '\n';
    std::string err;
    // Best effort, like the Julia original: the return value is not fatal here.
    read_until_ok(proc, spec.name, 50.0, debug, "greeting", false, err, io);
    return true;
}

void shutdown_engine(Process& proc, const std::string& engine_name, bool debug,
                     const GameOutput* io) {
    if (debug)
        out_stream(io) << "[DEBUG] Shutting down engine: " << engine_name << '\n';
    proc.shutdown(2.0);
}

MatchResult play_one_match(const EngineSpec& engine1, const EngineSpec& engine2,
                           double time_limit_s, const std::string& starting_position, bool debug,
                           Process* proc1_in, Process* proc2_in, const GameOutput* io) {
    out_stream(io) << "White: " << engine1.name << " vs Black: " << engine2.name << '\n';
    int plies = 0; // moves successfully applied to the tracked board
    auto finish = [&plies](MatchResult r) {
        r.plies = plies;
        return r;
    };
    const EngineSpec* specs[2] = {&engine1, &engine2};
    Process owned1;
    Process owned2;
    Process* procs[2] = {proc1_in, proc2_in};
    for (int i = 0; i < 2; ++i) {
        if (procs[i] == nullptr) {
            Process& p = (i == 0) ? owned1 : owned2;
            if (!spawn_and_greet(p, *specs[i], debug, io)) {
                std::string cmd_str;
                for (size_t k = 0; k < specs[i]->cmd.size(); ++k) {
                    if (k > 0)
                        cmd_str += ' ';
                    cmd_str += specs[i]->cmd[k];
                }
                return finish({false, Color::None,
                               "Engine " + specs[i]->name + " failed: could not spawn `" +
                                   cmd_str + "`"});
            }
            procs[i] = &p;
        }
    }

    // Start a new game - Base+MLP is standard Hive with all expansions.
    std::string game_state = "Base+MLP;InProgress;white[1]";
    if (!starting_position.empty())
        game_state += ";" + starting_position;

    Board boards[2] = {parse_game_string(game_state), parse_game_string(game_state)};

    for (int i = 0; i < 2; ++i) {
        if (debug)
            out_stream(io) << "[DEBUG] Sending newgame to engine " << (i + 1) << ": " << game_state
                           << '\n';
        if (!procs[i]->write_line("newgame " + game_state))
            return finish({false, Color::None,
                           "Engine " + specs[i]->name + " failed: could not write newgame"});
        std::string err;
        const ReadOkStatus st =
            read_until_ok(*procs[i], specs[i]->name, 10.0, debug, "newgame", true, err, io);
        if (st == ReadOkStatus::Rejected)
            return finish({false, Color::None,
                           "Engine " + specs[i]->name +
                               " failed: engine rejected a command during newgame: " + err});
        if (st == ReadOkStatus::Timeout)
            return finish({false, Color::None,
                           "Engine " + specs[i]->name + " failed: timed out during newgame"});
    }

    std::vector<std::string> move_history;
    int cur = 0; // 0 = engine1 (White), 1 = engine2 (Black)
    constexpr int max_moves = 500;
    int move_number = 0;
    while (move_number < max_moves) {
        ++move_number;
        if (debug)
            out_stream(io) << "[DEBUG] Move " << move_number << " starting, "
                           << (cur == 0 ? "White" : "Black") << " to play\n";

        // Ask the current engine for its best move.
        const std::string path_lc = to_lower(specs[cur]->path_hint);
        std::string bestmove_cmd;
        if (path_lc.find("nokamute") != std::string::npos)
            bestmove_cmd = "bestmove seconds " + format_seconds(time_limit_s);
        else
            bestmove_cmd = "bestmove time 00:00:0" + format_seconds(time_limit_s);
        if (!procs[cur]->write_line(bestmove_cmd))
            return finish({false, Color::None,
                           "Engine " + specs[cur]->name + " failed: could not write bestmove"});
        const double response_timeout_s = std::max(5.0, time_limit_s + 2.0);
        const std::string best_move =
            read_bestmove(*procs[cur], specs[cur]->name, response_timeout_s, debug, io);
        if (debug)
            out_stream(io) << "[DEBUG] Bestmove received: " << best_move << '\n';

        if (best_move.empty())
            break;

        move_history.push_back(best_move);

        // Update the in-process boards with the move.
        const auto action = action_from_move_string(boards[0], best_move);
        if (!action.has_value())
            return finish({false, Color::None,
                           "Engine " + specs[cur]->name + " failed: cannot parse move `" +
                               best_move + "`"});
        boards[0].do_action(*action);
        boards[1].do_action(*action);
        ++plies;

        // Check for endgame on the tracked board.
        if (boards[0].gameover) {
            out_stream(io) << "=== Game Over ===\n";
            out_stream(io) << build_game_string(boards[0], move_history, Variant::MLP) << '\n';
            if (boards[0].victor == Color::White)
                out_stream(io) << "Winner: White (" << engine1.name << ")\n\n";
            else if (boards[0].victor == Color::Black)
                out_stream(io) << "Winner: Black (" << engine2.name << ")\n\n";
            else
                out_stream(io) << "Draw between " << engine1.name << " and " << engine2.name
                               << "\n\n";
            return finish({true, boards[0].victor, ""});
        }

        game_state += ";" + best_move;

        // Send the move to both engines, reading both replies before reporting
        // a rejection so the reused engine pipes stay in sync.
        std::string play_error;
        for (int k = 0; k < 2; ++k) {
            const int i = (k == 0) ? cur : 1 - cur;
            if (!procs[i]->write_line("play " + best_move) && play_error.empty())
                play_error =
                    "Engine " + specs[i]->name + " failed: could not write play " + best_move;
            std::string err;
            const ReadOkStatus st = read_until_ok(*procs[i], specs[i]->name, 10.0, debug,
                                                  "play " + best_move, true, err, io);
            if (play_error.empty()) {
                if (st == ReadOkStatus::Rejected)
                    play_error = "Engine " + specs[i]->name +
                                 " failed: engine rejected a command during play " + best_move +
                                 ": " + err;
                else if (st == ReadOkStatus::Timeout)
                    play_error =
                        "Engine " + specs[i]->name + " failed: timed out during play " + best_move;
            }
        }
        if (!play_error.empty())
            return finish({false, Color::None, play_error});

        cur = 1 - cur;
    }

    if (move_number >= max_moves)
        out_stream(io) << "=== Game aborted after " << max_moves << " moves (forced draw) ===\n";
    return finish({true, Color::Draw, ""});
}

namespace {

// Parallel faceoff (PARALLEL_ARENANT_PLAN.md): the games of one faceoff run on
// a worker pool, each game in its own pair of engine processes (play_one_match
// with null procs spawns and owns them). Every game logs into its own buffer;
// the slots are merged in task order, so the report keeps the sequential
// structure. Faceoffs themselves stay sequential.
Results faceoff_parallel(const EngineSpec& engine1, const EngineSpec& engine2,
                         const ArenaOptions& options,
                         const std::vector<std::string>& positions) {
    const size_t n = std::min(static_cast<size_t>(options.max_positions), positions.size());
    const std::vector<size_t> selected =
        select_slice_indices(n, options.slice_index, options.slice_count);
    const std::vector<GameTask> tasks = build_game_tasks_for(selected, options.reps);
    const size_t total_games = options.max_games > 0
                                   ? std::min(tasks.size(), static_cast<size_t>(options.max_games))
                                   : tasks.size();

    std::vector<PerGameResult> slots(tasks.size());
    std::mutex io_mutex;
    std::atomic<size_t> completed{0};
    const size_t checkpoint_every = 20 * static_cast<size_t>(std::max(1, options.jobs));

    human_out(options) << "Playing up to " << options.jobs << " games in parallel (--jobs "
                       << options.jobs << ")\n";

    auto player = [&](size_t t) {
        const GameTask& task = tasks[t];
        std::ostringstream log;
        const GameOutput io{&log, &log};
        const EngineSpec& white = task.engine1_is_white ? engine1 : engine2;
        const EngineSpec& black = task.engine1_is_white ? engine2 : engine1;
        MatchResult result;
        try {
            // Justified exception use: the dialect bans try/catch in engine
            // code; this is the arena tool, and an exception escaping a worker
            // thread would std::terminate the whole run. Per-game failure
            // isolation is the point of the parallel mode (plan section 4).
            result = play_one_match(white, black, options.time_limit_s,
                                    positions[task.position_index], options.full_debug,
                                    nullptr, nullptr, &io);
        } catch (const std::exception& e) {
            result = MatchResult{false, Color::None, std::string("exception: ") + e.what()};
        }
        const size_t done_count = completed.fetch_add(1, std::memory_order_relaxed) + 1;
        std::lock_guard<std::mutex> lock(io_mutex);
        slots[t].result = std::move(result);
        slots[t].log = log.str();
        slots[t].done = true;
        // The JSONL line goes to stdout (the machine-readable stream); the
        // human-readable per-game log follows it on the human stream.
        emit_jsonl_game(options, engine1.name, engine2.name, task.position_index, task.rep,
                        task.engine1_is_white, slots[t].result);
        human_out(options) << "--- game: position " << (task.position_index + 1) << ", rep "
                           << (task.rep + 1) << ", "
                           << (task.engine1_is_white ? "game 1 (engine1 White)"
                                                     : "game 2 (engine2 White)")
                           << " ---\n";
        human_out(options) << slots[t].log;
        if (!slots[t].result.ok)
            std::cerr << "Warning: " << game_label(task) << ": " << slots[t].result.error << '\n';
        if (done_count % checkpoint_every == 0) {
            Results snapshot;
            std::vector<std::string> snapshot_errors;
            size_t snapshot_positions = 0;
            merge_game_slots(tasks, slots, snapshot, snapshot_errors, snapshot_positions);
            human_out(options) << format_results_block(snapshot, snapshot_positions, total_games,
                                                       n, engine1.name, engine2.name,
                                                       snapshot_errors);
        }
    };

    run_parallel_tasks(tasks.size(), options.jobs, options.max_games, player);

    Results results;
    std::vector<std::string> errors_log;
    size_t positions_played = 0;
    merge_game_slots(tasks, slots, results, errors_log, positions_played);

    const std::string block = format_results_block(results, positions_played, total_games, n,
                                                   engine1.name, engine2.name, errors_log);
    human_out(options) << block;
    if (!options.results_path.empty()) {
        std::ofstream out(options.results_path, std::ios::app);
        out << block;
    }
    human_out(options) << std::string(70, '=') << '\n';
    return results;
}

} // namespace

Results faceoff(const EngineSpec& engine1, const EngineSpec& engine2, const ArenaOptions& options) {
    const std::string bar(70, '=');
    human_out(options) << "\n"
                       << bar << "\nFaceoff between:\nEngine 1: " << engine1.name
                       << "\nEngine 2: " << engine2.name << "\n"
                       << bar << "\n\n";

    const std::vector<std::string> positions = read_positions(options.positions_file);

    if (options.jobs > 1)
        return faceoff_parallel(engine1, engine2, options, positions);

    // In jsonl mode the games' human-readable output moves to stderr so stdout
    // stays a clean JSONL stream; text mode passes nullptr (the classic
    // std::cout/std::cerr routing), byte-identical to before --format existed.
    const GameOutput jsonl_human_io{&std::cerr, &std::cerr};
    const GameOutput* game_io =
        options.format == OutputFormat::Jsonl ? &jsonl_human_io : nullptr;

    // Spawn the engines once and reuse them across all games.
    Process proc1;
    Process proc2;
    if (!spawn_and_greet(proc1, engine1, options.full_debug, game_io) ||
        !spawn_and_greet(proc2, engine2, options.full_debug, game_io)) {
        std::cerr << "Warning: could not spawn engines for faceoff " << engine1.name << " vs "
                  << engine2.name << '\n';
        return {};
    }

    Results results;
    std::vector<std::string> errors_log;

    const size_t n = std::min(static_cast<size_t>(options.max_positions), positions.size());
    const std::vector<size_t> selected =
        select_slice_indices(n, options.slice_index, options.slice_count);
    // Planned totals for the played/total display: every selected position gets
    // `reps` reps of two games (both color assignments), unless --max-games
    // lowers the cap.
    const size_t planned_games = selected.size() * static_cast<size_t>(options.reps) * 2;
    const size_t total_games = options.max_games > 0
                                   ? std::min(planned_games, static_cast<size_t>(options.max_games))
                                   : planned_games;
    const size_t total_positions = n;
    // Games attempted so far (successful + errored); the --max-games cap applies to these.
    auto games_attempted = [&results]() { return results.total_games + results.errors; };
    auto cap_reached = [options, &games_attempted]() {
        return options.max_games > 0 && games_attempted() >= options.max_games;
    };

    size_t positions_played = 0;
    for (const size_t i : selected) {
        const size_t pos_idx = i + 1;
        positions_played = pos_idx;
        human_out(options) << "Position " << pos_idx << '\n';
        for (int rep = 0; rep < options.reps; ++rep) {
            human_out(options) << "Starting from " << positions[i] << '\n';

            // Game 1: engine1 as White, engine2 as Black.
            const MatchResult r1 = play_one_match(engine1, engine2, options.time_limit_s,
                                                  positions[i], options.full_debug, &proc1, &proc2,
                                                  game_io);
            emit_jsonl_game(options, engine1.name, engine2.name, i, rep, true, r1);
            if (!r1.ok) {
                ++results.errors;
                const std::string msg =
                    "Position " + std::to_string(pos_idx) + ", Game 1 (Engine1 White): " + r1.error;
                errors_log.push_back(msg);
                std::cerr << "Warning: " << msg << '\n';
            } else {
                if (r1.victor == Color::White)
                    ++results.engine1;
                else if (r1.victor == Color::Black)
                    ++results.engine2;
                else
                    ++results.draws;
                ++results.total_games;
            }
            if (cap_reached())
                break;

            // Game 2: engine2 as White, engine1 as Black.
            const MatchResult r2 = play_one_match(engine2, engine1, options.time_limit_s,
                                                  positions[i], options.full_debug, &proc2, &proc1,
                                                  game_io);
            emit_jsonl_game(options, engine1.name, engine2.name, i, rep, false, r2);
            if (!r2.ok) {
                ++results.errors;
                const std::string msg =
                    "Position " + std::to_string(pos_idx) + ", Game 2 (Engine2 White): " + r2.error;
                errors_log.push_back(msg);
                std::cerr << "Warning: " << msg << '\n';
            } else {
                if (r2.victor == Color::White)
                    ++results.engine2;
                else if (r2.victor == Color::Black)
                    ++results.engine1;
                else
                    ++results.draws;
                ++results.total_games;
            }
            if (cap_reached())
                break;
        }

        if (cap_reached())
            break;

        if (pos_idx > 5 && pos_idx % 10 == 0)
            human_out(options) << format_results_block(results, positions_played, total_games,
                                                       total_positions, engine1.name, engine2.name,
                                                       errors_log);
    }

    const std::string block =
        format_results_block(results, positions_played, total_games, total_positions, engine1.name,
                             engine2.name, errors_log);
    human_out(options) << block;

    if (!options.results_path.empty()) {
        std::ofstream out(options.results_path, std::ios::app);
        out << block;
    }

    shutdown_engine(proc1, engine1.name, options.full_debug, game_io);
    shutdown_engine(proc2, engine2.name, options.full_debug, game_io);
    human_out(options) << bar << '\n';
    return results;
}

void run_arena(const ArenaOptions& options) {
    if (!options.results_path.empty()) {
        std::ofstream out(options.results_path, std::ios::trunc);
    }

    std::ifstream in(options.engines_file);
    if (!in) {
        std::cerr << "Error: engines file not found: " << options.engines_file << '\n';
        return;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const auto engines = parse_engines_yaml(ss.str());

    auto get_list = [&engines](const std::string& key) -> std::vector<std::string> {
        const auto it = engines.find(key);
        return it != engines.end() ? it->second : std::vector<std::string>{};
    };
    const std::vector<std::string> intsect_entries = get_list("intsect");
    const std::vector<std::string> existing_entries = get_list("existing_engines");

    // Relative engine entries resolve against the engines file's directory,
    // which is "engines" for the default engines file.
    std::string engines_dir = std::filesystem::path(options.engines_file).parent_path().string();
    if (engines_dir.empty())
        engines_dir = "engines";

    const std::vector<EngineSpec> intsect_specs =
        parse_engine_list(intsect_entries, engines_dir, human_out(options));
    const std::vector<EngineSpec> existing_specs =
        parse_engine_list(existing_entries, engines_dir, human_out(options));

    if (intsect_specs.empty()) {
        human_out(options) << "No valid intsect engines found; making external entries fight.\n";
        for (size_t i = 0; i + 1 < existing_specs.size(); ++i)
            faceoff(existing_specs[i], existing_specs[i + 1], options);
        return;
    }

    // Play each intsect engine against the next one.
    for (size_t i = 0; i + 1 < intsect_specs.size(); ++i)
        faceoff(intsect_specs[i], intsect_specs[i + 1], options);

    // Make all existing engines fight the latest intsect.
    const EngineSpec& latest_intsect = intsect_specs.back();
    for (const EngineSpec& existing : existing_specs)
        faceoff(latest_intsect, existing, options);

    // And check if the new engine is better against the existing engines than the
    // previous build.
    if (intsect_specs.size() > 1) {
        const EngineSpec& runner_up_intsect = intsect_specs[intsect_specs.size() - 2];
        for (const EngineSpec& existing : existing_specs)
            faceoff(runner_up_intsect, existing, options);
    }
}

} // namespace intsect::arenant
