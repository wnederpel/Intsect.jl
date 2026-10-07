#include "types.hpp"

#include <array>

namespace intsect {

// struct TTCompact =

struct TTEntry {
    u16 key;         // 2 bytes
    i16 score;       // 2 bytes
    u8 depth;        // 1 byte
    u8 genBound8;    // 1 byte:
                     //   5 bits for the generation
                     //   2 for bound type (Exact 0, Lower 1, Upper 2),
                     //   1 for pv flag
    u32 best_action; // 4 bytes
    // total: 10 bytes, we created this by moving the static eval to it's own cache.
};
// u16 evaluation;  // 2 bytes

struct TT {
    std::array<u8, GRID_SIZE> tiles{};

  public:
    explicit TranspositionTable(usize table_size_mb);

    get
};

} // namespace intsect