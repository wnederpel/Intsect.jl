#pragma once

#include "action.hpp"
#include "types.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace intsect {

inline constexpr u8 GENERATION_BITS = 5;
inline constexpr u8 GENERATION_MASK = (1 << 5) - 1;
inline constexpr u8 BOUND_BITS = 2;
inline constexpr u8 BOUND_MASK = (1 << 2) - 1;
inline constexpr u8 PV_BITS = 1;

enum class Bound : u8 { EXACT, LOWER_BOUND, UPPER_BOUND };

// Computes the 16-bit verification key from a 64-bit zobrist hash.
// XOR-folds all bits so the middle bits (unused by the power-of-2 cluster index)
// still contribute to collision detection.
[[nodiscard]] inline constexpr u16 tt_key_from_hash(u64 hash) noexcept {
    return u16(hash >> 48) ^ u16(hash >> 24) ^ u16(hash);
}

struct TTData {
    Action action;
    u16 key;
    i16 score;
    u8 depth;
    u8 generation;
    Bound bound;
    bool pv;
};

struct TTEntry {
    // the compact representation of an action is 32 bits, but that would make the whole struct 4
    // byte aligned (so 12 bytes in total), so we split up the action is 2x2bytes
    u16 best_action_low;  // 2 bytes
    u16 best_action_high; // 2 bytes
    u16 key;              // 2 bytes
    i16 score;            // 2 bytes
    u8 depth;             // 1 byte
    u8 genBound8;         // 1 byte:
                          //   5 bits for the generation
                          //   2 for bound type (Exact 0, Lower 1, Upper 2),
                          //   1 for pv flag
    // total: 10 bytes, the static eval is in it's own cache to made sure 3 TTEntries fit in 32
    // bytes
    [[nodiscard]] u32 compact_best_action() const noexcept {
        return u32(best_action_low) | (u32(best_action_high) << 16);
    }

    TTData expand() const {
        return TTData{.action = Action(compact_best_action()),
                      .key = key,
                      .score = score,
                      .depth = depth,
                      .generation = u8(genBound8 & GENERATION_MASK),
                      .bound = Bound((genBound8 >> GENERATION_BITS) & BOUND_MASK),
                      .pv = bool(genBound8 >> (GENERATION_BITS + BOUND_BITS) & PV_BITS)};
    }

    inline void overwrite_if_better(TTData new_data, u8 curr_generation) {
        if (is_empty()) {
            overwrite(new_data);
            return;
        }
        if (key != new_data.key) {
            overwrite(new_data);
            return;
        }
        // Score-based replacement: prefer EXACT bound, deeper search, PV nodes, newer entries.
        // Aging penalty ensures stale entries from previous searches are eventually replaced.
        const int new_score = (new_data.bound == Bound::EXACT ? 1000 : 0) +
                              static_cast<int>(new_data.depth) * 4 + (new_data.pv ? 8 : 0);
        const int old_score = (expand().bound == Bound::EXACT ? 1000 : 0) +
                              static_cast<int>(depth) * 4 + (expand().pv ? 8 : 0) -
                              relative_age(curr_generation) * 2;
        if (new_score >= old_score) {
            overwrite(new_data);
        }
    }

    inline void overwrite(TTData new_data) {
        set_best_action(new_data.action.to_compact());
        key = new_data.key;
        score = new_data.score;
        depth = new_data.depth;
        genBound8 = u8(new_data.generation | (u8(new_data.bound) << GENERATION_BITS) |
                       (new_data.pv << (GENERATION_BITS + BOUND_BITS)));
    }

    void set_best_action(u32 action) noexcept {
        best_action_low = u16(action);
        best_action_high = u16(action >> 16);
    }

    [[nodiscard]] bool is_empty() const noexcept {
        return depth == 0 && key == 0 && score == 0 && genBound8 == 0 &&
               is_pass_compact(compact_best_action());
    }

    int relative_age(const u8 curr_generation) const noexcept {
        return (curr_generation - (genBound8 & GENERATION_MASK)) & GENERATION_MASK;
    }
};
// u16 evaluation;  // 2 bytes -> to it's own cache

static_assert(sizeof(TTEntry) == 10, "Suboptimal Cluster size");

inline constexpr TTEntry EMPTY_ENTRY = TTEntry{
    .best_action_low = u16(ActionKind::PASS),
    .best_action_high = 0,
    .key = 0,
    .score = 0,
    .depth = 0,
    .genBound8 = 0,
};

static constexpr int CLUSTER_SIZE = 3;

struct TTCluster {
    TTEntry entry[CLUSTER_SIZE];
    u16 padding = 0;
};

static_assert(sizeof(TTCluster) == 32, "Suboptimal Cluster size");

inline constexpr TTCluster EMPTY_CLUSTER = TTCluster{
    .entry = {EMPTY_ENTRY, EMPTY_ENTRY, EMPTY_ENTRY},
    .padding = 0,
};

struct ProbeResult {
    // A result consists of a pointer and the data, so the search code does not have to construct
    // the data and can write new results to the pointer
    TTEntry& entry;
    TTData data;
    bool hit;
};

struct TranspositionTable {
    std::vector<TTCluster> table{};
    u8 generation = 0;

    TranspositionTable(usize table_size_mb) {
        const usize requested_bytes = table_size_mb * 1024 * 1024;
        usize cluster_count = requested_bytes / sizeof(TTCluster);
        if (cluster_count == 0) {
            cluster_count = 1;
        }

        table.assign(cluster_count, EMPTY_CLUSTER);
    }

    ProbeResult probe(u64 hash) {
        const u16 top_hash = tt_key_from_hash(hash);
        const usize index = hash % table.size();
        TTCluster& cluster = table[index];
        // If we find the exact match just return that
        for (int i = 0; i < CLUSTER_SIZE; i++) {
            TTEntry& entry = cluster.entry[i];
            if (!entry.is_empty() && entry.key == top_hash) {
                return ProbeResult{
                    .entry = entry,
                    .data = entry.expand(),
                    .hit = true,
                };
            }
        }
        for (int i = 0; i < CLUSTER_SIZE; i++) {
            if (cluster.entry[i].is_empty()) {
                TTEntry& empty_entry = cluster.entry[i];
                return ProbeResult{
                    .entry = empty_entry,
                    .data = empty_entry.expand(),
                    .hit = false,
                };
            }
        }
        // Otherwise find some shallow result
        int min_depth = std::numeric_limits<int>::max();
        int shallow_result_index = 0;
        for (int i = 0; i < CLUSTER_SIZE; i++) {
            TTEntry& entry = cluster.entry[i];
            // Stockfish weights the relative age 8 times as heavy as the depth but I don't believe
            // in that, and this is my engine!
            const auto entry_depth = entry.depth - 2 * entry.relative_age(generation);
            if (entry_depth < min_depth) {
                min_depth = entry_depth;
                shallow_result_index = i;
            }
        }
        TTEntry& shallow_entry = cluster.entry[shallow_result_index];
        return ProbeResult{
            .entry = shallow_entry,
            .data = shallow_entry.expand(),
            .hit = false,
        };
    }

    void new_search() {
        generation += 1;
    }

    void clear() {
        std::fill(table.begin(), table.end(), EMPTY_CLUSTER);
        generation = 0;
    }

    [[nodiscard]] u64 entry_capacity() const noexcept {
        return u64(table.size()) * CLUSTER_SIZE;
    }

    [[nodiscard]] u64 occupied_entry_count() const noexcept {
        u64 occupied = 0;
        for (const TTCluster& cluster : table) {
            for (const TTEntry& entry : cluster.entry) {
                occupied += static_cast<u64>(!entry.is_empty());
            }
        }
        return occupied;
    }

    [[nodiscard]] double fullness_permille() const noexcept {
        const u64 capacity = entry_capacity();
        if (capacity == 0) {
            return 0.0;
        }
        return static_cast<double>(occupied_entry_count()) * 1000.0 / static_cast<double>(capacity);
    }
};

} // namespace intsect