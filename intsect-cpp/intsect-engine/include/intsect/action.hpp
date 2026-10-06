#pragma once

#include "tile.hpp"

#include <cstdint>

namespace intsect {

enum class ActionKind : u8 { Move, Climb, Placement, Pass };

struct Action {

    ActionKind kind = ActionKind::Pass;
    int from = INVALID_LOC;
    int to = INVALID_LOC;
    u8 tile = 0;

    [[nodiscard]] static Action make_move(int from, int to) noexcept {
        return {ActionKind::Move, from, to, 0};
    }
    [[nodiscard]] static Action make_climb(int from, int to) noexcept {
        return {ActionKind::Climb, from, to, 0};
    }
    [[nodiscard]] static Action make_placement(int to, u8 tile) noexcept {
        return {ActionKind::Placement, INVALID_LOC, to, tile};
    }
    [[nodiscard]] static Action make_pass() noexcept {
        return {ActionKind::Pass, INVALID_LOC, INVALID_LOC, 0};
    }

    bool operator==(const Action&) const = default;
};

} // namespace intsect