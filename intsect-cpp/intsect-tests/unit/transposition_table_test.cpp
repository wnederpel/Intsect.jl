#include "intsect/transposition_table.hpp"

#include <doctest/doctest.h>

using namespace intsect;

TEST_CASE("Transposition table probe returns writable entries and tracks occupancy") {
    TranspositionTable table(0);
    constexpr u64 hash = 0x1234;

    CHECK(table.entry_capacity() == CLUSTER_SIZE);
    CHECK(table.occupied_entry_count() == 0);
    CHECK(table.fullness_permille() == 0);

    ProbeResult miss = table.probe(hash);
    CHECK_FALSE(miss.hit);
    miss.entry.overwrite(TTData{
        .action = Action::make_pass(),
        .key = u16(hash >> 48),
        .score = 42,
        .depth = 4,
        .generation = 0,
        .bound = Bound::EXACT,
        .pv = false,
    });

    ProbeResult hit = table.probe(hash);
    CHECK(hit.hit);
    CHECK(hit.data.score == 42);
    CHECK(hit.data.action == Action::make_pass());
    CHECK(table.occupied_entry_count() == 1);
    CHECK(table.fullness_permille() == doctest::Approx(1000.0 / 3.0));

    hit.entry.score = 17;
    CHECK(table.probe(hash).data.score == 17);

    table.generation = 7;
    table.clear();
    CHECK(table.generation == 0);
    CHECK(table.occupied_entry_count() == 0);
    CHECK(table.fullness_permille() == 0);
    CHECK_FALSE(table.probe(hash).hit);
}
