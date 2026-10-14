#pragma once

#include "action.hpp"
#include "tile_string.hpp"

#include <string>

namespace intsect {

inline std::string action_debug_string(const Action& action) {
    std::string result;
    switch (action.kind) {
    case ActionKind::MOVE:
        result = "Move";
        break;
    case ActionKind::CLIMB:
        result = "Climb";
        break;
    case ActionKind::PLACEMENT:
        result = "Placement";
        break;
    case ActionKind::PASS:
        return "Pass";
    }

    result += " from=" + std::to_string(action.from);
    result += " to=" + std::to_string(action.to);
    if (action.kind == ActionKind::PLACEMENT)
        result += " tile=" + tile_name(action.tile);
    return result;
}

} // namespace intsect