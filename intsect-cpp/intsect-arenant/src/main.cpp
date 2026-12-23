// intsect-arenant: arena runner that pits UHP engine binaries against each other.
// C++ port of the Julia arenant (src/arenant/arenant.jl + scripts/arenant.jl).

#include "intsect_arenant/arenant.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_usage() {
    std::cout << "Usage: intsect-arenant [options]\n"
              << "\n"
              << "Runs the arenant: reads an engines file, plays faceoffs over the starting\n"
              << "positions, and writes a RESULTS block per faceoff.\n"
              << "\n"
              << "Options:\n"
              << "  --engines-file PATH    Engines YAML file (default: ./engines/engines.yaml)\n"
              << "  --positions-file PATH  Starting positions (default: ./starting_positions.txt)\n"
              << "  --results-path PATH    Append results to this file (default: none)\n"
              << "  --time-limit SECONDS   Thinking time per move (default: 0.025)\n"
              << "  --max-positions N      Play at most N positions (default: 300)\n"
              << "  --reps N               Games per color assignment per position (default: 2)\n"
              << "  --max-games N          Stop after N games attempted (default: 0 = no cap)\n"
              << "  --jobs N, -j N         Parallel games per faceoff (default: 4; 1 = sequential)\n"
              << "  --format FMT           text (default) or jsonl: one JSON line per game on\n"
              << "                         stdout, human-readable output moved to stderr\n"
              << "  --slice I/N            Play only positions with index % N == I (0-based,\n"
              << "                         after --max-positions capping; default 0/1 = all)\n"
              << "  --debug                Print warnings for failed games\n"
              << "  --full-debug           Print all engine I/O\n"
              << "  -h, --help             Show this help\n"
              << "\n"
              << "Engines file entries:\n"
              << "  <path>           Engine executable (relative to the engines file's dir)\n"
              << "  latest           Highest-version intsect-cli-<version>[.exe] in that dir\n"
              << "  intsect <folder> JuliaC bundle folder with bin/intsect.exe\n";
}

} // namespace

int main(int argc, char** argv) {
    intsect::arenant::ArenaOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Error: missing value for " << arg << '\n';
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--engines-file")
            options.engines_file = next();
        else if (arg == "--positions-file")
            options.positions_file = next();
        else if (arg == "--results-path")
            options.results_path = next();
        else if (arg == "--time-limit")
            options.time_limit_s = std::stod(next());
        else if (arg == "--max-positions")
            options.max_positions = std::stoi(next());
        else if (arg == "--reps")
            options.reps = std::stoi(next());
        else if (arg == "--max-games")
            options.max_games = std::stoi(next());
        else if (arg == "--jobs" || arg == "-j")
            options.jobs = std::stoi(next());
        else if (arg == "--format") {
            const std::string fmt = next();
            if (fmt == "text")
                options.format = intsect::arenant::OutputFormat::Text;
            else if (fmt == "jsonl")
                options.format = intsect::arenant::OutputFormat::Jsonl;
            else {
                std::cerr << "Error: --format must be 'text' or 'jsonl', got: " << fmt << '\n';
                std::exit(2);
            }
        } else if (arg == "--slice") {
            const std::string spec = next();
            if (!intsect::arenant::parse_slice_spec(spec, options.slice_index,
                                                    options.slice_count)) {
                std::cerr << "Error: --slice must be I/N with 0 <= I < N, got: " << spec << '\n';
                std::exit(2);
            }
        } else if (arg == "--debug")
            options.debug = true;
        else if (arg == "--full-debug")
            options.full_debug = true;
        else if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Error: unknown argument: " << arg << '\n';
            print_usage();
            return 2;
        }
    }
    intsect::arenant::run_arena(options);
    return 0;
}
