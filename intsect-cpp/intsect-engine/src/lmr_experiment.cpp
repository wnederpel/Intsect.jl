// TEMPORARY EXPERIMENT INSTRUMENTATION — see lmr_experiment.hpp.
// Runtime selection of the LMR condition variant for the experiment matches.

// getenv is deprecated by the MSVC CRT; this file is temporary experiment
// instrumentation, so opt out of the deprecation warning instead of using the
// secure CRT variants.
#define _CRT_SECURE_NO_WARNINGS

#include "intsect/lmr_experiment.hpp"

#include <cctype>
#include <cstdlib>
#include <string>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace intsect::lmr_experiment {

namespace {

[[nodiscard]] Variant variant_from_name(const std::string& name) {
    if (name == "loop") {
        return Variant::Loop;
    }
    if (name == "elbow") {
        return Variant::Elbow;
    }
    if (name == "notch") {
        return Variant::Notch;
    }
    if (name == "bugplace") {
        return Variant::BugPlace;
    }
    if (name == "allplace") {
        return Variant::AllPlace;
    }
    if (name == "half") {
        return Variant::Half;
    }
    if (name == "threequarter") {
        return Variant::ThreeQuarter;
    }
    if (name == "nopv") {
        return Variant::NoPv;
    }
    if (name == "queenadj") {
        return Variant::QueenAdj;
    }
    if (name == "eqclose") {
        return Variant::EqClose;
    }
    if (name == "mqclose") {
        return Variant::MqClose;
    }
    if (name == "noclimb") {
        return Variant::NoClimb;
    }
    if (name == "nobeta") {
        return Variant::NoBeta;
    }
    if (name == "combo") {
        return Variant::Combo;
    }
    if (name == "twoandahalf") {
        return Variant::TwoAndAHalf;
    }
    if (name == "early") {
        return Variant::Early;
    }
    return Variant::Simple;
}

// The token after "lmr-" in the executable's file name, e.g.
// "intsect-cli-test-lmr-loop.exe" -> "loop". Only the file name component is
// searched so directory names containing "lmr-" cannot shadow it.
[[nodiscard]] std::string variant_token_from_filename(const std::string& path) {
    const usize slash = path.find_last_of("/\\");
    const std::string filename = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::string marker = "lmr-";
    const usize pos = filename.find(marker);
    if (pos == std::string::npos) {
        return "";
    }
    const usize start = pos + marker.size();
    usize end = start;
    while (end < filename.size() &&
           std::isalpha(static_cast<unsigned char>(filename[end])) != 0) {
        ++end;
    }
    return filename.substr(start, end - start);
}

[[nodiscard]] std::string own_executable_path() {
#ifdef _WIN32
    char buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    return std::string(buffer, length);
#else
    return "";
#endif
}

} // namespace

[[nodiscard]] Variant selected_variant() {
    static const Variant variant = [] {
        if (const char* env = std::getenv("INTSECT_LMR_VARIANT"); env != nullptr && *env != '\0') {
            return variant_from_name(env);
        }
        return variant_from_name(variant_token_from_filename(own_executable_path()));
    }();
    return variant;
}

[[nodiscard]] const char* variant_name(Variant variant) noexcept {
    switch (variant) {
    case Variant::Simple:
        return "simple";
    case Variant::Loop:
        return "loop";
    case Variant::Elbow:
        return "elbow";
    case Variant::Notch:
        return "notch";
    case Variant::BugPlace:
        return "bugplace";
    case Variant::AllPlace:
        return "allplace";
    case Variant::Half:
        return "half";
    case Variant::ThreeQuarter:
        return "threequarter";
    case Variant::NoPv:
        return "nopv";
    case Variant::QueenAdj:
        return "queenadj";
    case Variant::EqClose:
        return "eqclose";
    case Variant::MqClose:
        return "mqclose";
    case Variant::NoClimb:
        return "noclimb";
    case Variant::NoBeta:
        return "nobeta";
    case Variant::Combo:
        return "combo";
    case Variant::TwoAndAHalf:
        return "twoandahalf";
    case Variant::Early:
        return "early";
    }
    return "unknown";
}

} // namespace intsect::lmr_experiment
