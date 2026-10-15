#pragma once

#include "tile.hpp"

namespace intsect {

enum class ActionKind : u8 { MOVE, CLIMB, PLACEMENT, PASS };

using ActionCompact = u32;

struct Action {

    static constexpr u32 LOCATION_MASK = (1u << 11) - 1u;
    static constexpr int LOCATION_SIGN_BIT = 1 << 10;
    static constexpr int LOCATION_RANGE = 1 << 11;

    ActionKind kind = ActionKind::PASS;
    int from = INVALID_LOC;
    int to = INVALID_LOC;
    u8 tile = 0;

    static constexpr int decode_location(u32 encoded_location) noexcept {
        int location = static_cast<int>(encoded_location & LOCATION_MASK);
        if ((location & LOCATION_SIGN_BIT) != 0)
            location -= LOCATION_RANGE;
        return location;
    }

    Action() = default;

    Action(ActionKind action_kind, int from_loc, int to_loc, u8 action_tile) noexcept
        : kind(action_kind), from(from_loc), to(to_loc), tile(action_tile) {}

    // first 2 bit are the action kind, next 11 the from, next 11 the to, next 8 the tile
    explicit Action(u32 compact_representation) noexcept
        : kind(static_cast<ActionKind>(static_cast<u64>(compact_representation) & ((1 << 2) - 1))),
          from(decode_location(compact_representation >> 2)),
          to(decode_location(compact_representation >> (11 + 2))),
          tile(static_cast<u8>((static_cast<u64>(compact_representation) >> (11 + 11 + 2)) &
                               ((1 << 8) - 1))) {}

    u32 to_compact() const noexcept {
        u32 result = 0;
        // We want to store / decode the exact bits of the int.
        // Shifting negative numbers is undefined behavior.
        // So first cast to an unsigned int, then shift
        result |= static_cast<u32>(static_cast<u8>(kind));
        result |= (static_cast<u32>(from) & LOCATION_MASK) << 2;
        result |= (static_cast<u32>(to) & LOCATION_MASK) << (11 + 2);
        result |= static_cast<u32>(tile) << (11 + 11 + 2);
        return static_cast<u32>(result);
    }

    [[nodiscard]] static Action make_move(int from, int to) noexcept {
        return {ActionKind::MOVE, from, to, 0};
    }
    [[nodiscard]] static Action make_climb(int from, int to) noexcept {
        return {ActionKind::CLIMB, from, to, 0};
    }
    [[nodiscard]] static Action make_placement(int to, u8 tile) noexcept {
        return {ActionKind::PLACEMENT, NOT_PLACED, to, tile};
    }
    [[nodiscard]] static Action make_pass() noexcept {
        return {ActionKind::PASS, INVALID_LOC, INVALID_LOC, 0};
    }

    bool operator==(const Action&) const = default;
};

inline bool is_pass_compact(u32 action) {
    return static_cast<ActionKind>(static_cast<u64>(action) & ((1 << 2) - 1)) == ActionKind::PASS;
}

} // namespace intsect