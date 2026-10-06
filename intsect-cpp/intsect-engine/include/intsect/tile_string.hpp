#pragma once

#include "tile.hpp"

#include <string>

namespace intsect {

inline std::string tile_name(uint8_t tile) {
    if (tile == EMPTY_TILE)
        return "empty";

    const Color color = get_tile_color(tile);
    const Bug bug = get_tile_bug(tile);
    const uint8_t bug_num = get_tile_bug_num(tile);

    std::string name;
    name += (color == Color::White) ? 'w' : 'b';

    switch (bug) {
    case Bug::ANT:
        name += 'A';
        name += std::to_string(static_cast<unsigned int>(bug_num + 1u));
        break;
    case Bug::GRASSHOPPER:
        name += 'G';
        name += std::to_string(static_cast<unsigned int>(bug_num + 1u));
        break;
    case Bug::BEETLE:
        name += 'B';
        name += std::to_string(static_cast<unsigned int>(bug_num + 1u));
        break;
    case Bug::SPIDER:
        name += 'S';
        name += std::to_string(static_cast<unsigned int>(bug_num + 1u));
        break;
    case Bug::QUEEN:
        name += 'Q';
        break;
    case Bug::LADYBUG:
        name += 'L';
        break;
    case Bug::PILLBUG:
        name += 'P';
        break;
    case Bug::MOSQUITO:
        name += 'M';
        break;
    }

    return name;
}

} // namespace intsect