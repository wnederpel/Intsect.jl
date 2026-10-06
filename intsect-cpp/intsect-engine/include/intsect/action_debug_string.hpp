#pragma once

#include "action.hpp"
#include "tile_string.hpp"

#include <string>

namespace intsect {

inline std::string action_debug_string(const Action& action) {
    std::string result;
    switch (action.kind) {
    case ActionKind::Move:
        result = "Move";
        break;
    case ActionKind::Climb:
        result = "Climb";
        break;
    case ActionKind::Placement:
        result = "Placement";
        break;
    case ActionKind::Pass:
        return "Pass";
    }

    result += " from=" + std::to_string(action.from);
    result += " to=" + std::to_string(action.to);
    if (action.kind == ActionKind::Placement)
        result += " tile=" + tile_name(action.tile);
    return result;
}

} // namespace intsect