// Tests for compact action encoding and decoding (action.hpp).
#include "intsect/action.hpp"

#include <doctest/doctest.h>

using namespace intsect;

TEST_CASE("Action compact representation round-trips all action kinds") {
    const Action actions[] = {
        Action::make_move(0, 255),
        Action::make_move(0, 1023),
        Action::make_climb(255, 0),
        Action::make_climb(255, 1023),
        Action::make_placement(42, EMPTY_TILE),
        Action::make_pass(),
    };

    for (const Action& action : actions) {
        CHECK(Action{action.to_compact()} == action);
    }
}