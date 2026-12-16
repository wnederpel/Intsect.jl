// Tests for the pure (process-free) parts of the C++ arenant:
// engines-file parsing, version comparison, "latest" resolution, engine entry
// parsing, position reading, results formatting, and bestmove time formatting.

#include "intsect_arenant/arenant.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

using intsect::arenant::ArenaOptions;
using intsect::arenant::EngineSpec;
using intsect::arenant::Results;
using namespace intsect::arenant;

TEST_CASE("parse_engines_yaml handles comments, empty lists, and items") {
    const std::string text =
        "intsect:\n"
        "  # - intsect 2026-03-06_1_negamax\n"
        "  # - source\n"
        "  []\n"
        "existing_engines:\n"
        "  - intsect-cli-1.0\n"
        "  - intsect-cli-1.1\n"
        "  # - intsect-cli-1.1-checkmate-fix\n";
    const auto m = parse_engines_yaml(text);
    REQUIRE(m.count("intsect") == 1);
    CHECK(m.at("intsect").empty());
    REQUIRE(m.at("existing_engines").size() == 2);
    CHECK(m.at("existing_engines")[0] == "intsect-cli-1.0");
    CHECK(m.at("existing_engines")[1] == "intsect-cli-1.1");
}

TEST_CASE("parse_engines_yaml handles inline lists and quoted scalars") {
    const auto m = parse_engines_yaml("intsect: [\"./build/intsect-cli.exe\", latest]\n"
                                      "existing_engines: latest\n");
    REQUIRE(m.at("intsect").size() == 2);
    CHECK(m.at("intsect")[0] == "./build/intsect-cli.exe");
    CHECK(m.at("intsect")[1] == "latest");
    CHECK(m.at("existing_engines").size() == 1);
    CHECK(m.at("existing_engines")[0] == "latest");
}

TEST_CASE("compare_versions orders dot-separated numeric versions") {
    CHECK(compare_versions("1.0", "1.0") == 0);
    CHECK(compare_versions("1.1", "1.0") > 0);
    CHECK(compare_versions("1.9", "1.10") < 0);
    CHECK(compare_versions("2", "1.99") > 0);
    CHECK(compare_versions("1.0", "1.0.1") < 0);
    CHECK(compare_versions("1.0-checkmate-fix", "1.0") > 0);
}

TEST_CASE("find_latest_engine picks the highest intsect-cli version") {
    const fs::path dir = fs::temp_directory_path() / "intsect-arenant-test-engines";
    fs::remove_all(dir);
    fs::create_directories(dir);
    for (const char* name :
         {"intsect-cli-1.0.exe", "intsect-cli-1.1.exe", "intsect-cli-1.10.exe",
          "intsect-cli-baseline.exe", "MzingaEngine.exe", "nokamute.exe"}) {
        std::ofstream(dir / name) << "x";
    }
    fs::create_directories(dir / "intsect-cli-9.9.exe"); // directories are not engines
    const auto latest = find_latest_engine(dir.string());
    REQUIRE(latest.has_value());
    CHECK(fs::path(*latest).filename().string() == "intsect-cli-1.10.exe");
    fs::remove_all(dir);
}

TEST_CASE("parse_engine_entry resolves latest, plain paths, and skips source") {
    const fs::path dir = fs::temp_directory_path() / "intsect-arenant-test-entries";
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::ofstream(dir / "intsect-cli-1.1.exe") << "x";

    const auto latest = parse_engine_entry("latest", dir.string());
    REQUIRE(latest.has_value());
    CHECK(latest->name == "intsect-cli-1.1");
    CHECK(latest->cmd.size() == 1);
    CHECK(latest->cmd[0] == latest->path_hint);

    const auto plain = parse_engine_entry("intsect-cli-1.1.exe", dir.string());
    REQUIRE(plain.has_value());
    CHECK(plain->name == "intsect-cli-1.1");

    const auto abs = parse_engine_entry((dir / "intsect-cli-1.1.exe").string(), dir.string());
    REQUIRE(abs.has_value());
    CHECK(abs->name == "intsect-cli-1.1");

    CHECK(!parse_engine_entry("source", dir.string()).has_value());
    CHECK(!parse_engine_entry("", dir.string()).has_value());
    CHECK(!parse_engine_entry("intsect missing-folder", dir.string()).has_value());
    fs::remove_all(dir);
}

TEST_CASE("read_positions skips blank lines and strips whitespace") {
    const fs::path f = fs::temp_directory_path() / "intsect-arenant-test-positions.txt";
    {
        std::ofstream out(f);
        out << "wL;bL /wL\n\n   \n  wS1;bL -wS1  \n";
    }
    const auto positions = read_positions(f.string());
    REQUIRE(positions.size() == 2);
    CHECK(positions[0] == "wL;bL /wL");
    CHECK(positions[1] == "wS1;bL -wS1");
    CHECK(read_positions((fs::temp_directory_path() / "does-not-exist.txt").string()).empty());
    fs::remove_all(f);
}

TEST_CASE("format_results_block matches the Julia output format") {
    Results r;
    r.engine1 = 47;
    r.engine2 = 43;
    r.draws = 4;
    r.total_games = 94;
    r.errors = 1;
    const std::string block = format_results_block(
        r, 100, 200, 150, "intsect-cli", "intsect-cli-1.1", {"Position 32, Game 1: boom"});
    const std::string expected =
        "\n"
        "======================================================================\n"
        "RESULTS intsect-cli vs intsect-cli-1.1\n"
        "======================================================================\n"
        "Games played: 94/200\n"
        "Positions played: 100/150\n"
        "Errors encountered: 1\n"
        "\n"
        "intsect-cli:\n"
        "  Wins: 47 / 94 (50.0%)\n"
        "\n"
        "intsect-cli-1.1:\n"
        "  Wins: 43 / 94 (45.7%)\n"
        "\n"
        "Draws: 4 / 94 (4.3%)\n"
        "\n"
        "ERRORS LOG\n"
        "Position 32, Game 1: boom\n"
        "======================================================================\n";
    CHECK(block == expected);
}

TEST_CASE("format_results_block with no games") {
    const Results r;
    const std::string block = format_results_block(r, 0, 0, 0, "a", "b", {});
    CHECK(block.find("No games completed successfully\n") != std::string::npos);
    CHECK(block.find("ERRORS LOG") == std::string::npos);
}

TEST_CASE("format_seconds prints Float64 like Julia") {
    CHECK(format_seconds(0.05) == "0.05");
    CHECK(format_seconds(1.0) == "1.0");
    CHECK(format_seconds(0.1) == "0.1");
    CHECK(format_seconds(2.5) == "2.5");
}
