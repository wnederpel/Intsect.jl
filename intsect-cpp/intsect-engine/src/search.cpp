
#include "intsect/search.hpp"

#include "intsect/action.hpp"
#include "intsect/action_debug_string.hpp"
#include "intsect/board.hpp"
#include "intsect/board_visualization.hpp"
#include "intsect/evaluate.hpp"
#include "intsect/game_string.hpp"
#include "intsect/lmr_experiment.hpp"
#include "intsect/move_generation.hpp"
#include "intsect/transposition_table.hpp"
#include "intsect/types.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <float.h>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>

namespace intsect {

// Mate scores (|score| >= MATE_SCORE_THRESHOLD) are stored in the TT relative to the root ply,
// so that a TT hit at a different search depth still yields the correct mate distance.
inline constexpr Value MATE_SCORE_THRESHOLD = CHECK_MATE - MAX_SEARCH_DEPTH;

// Any mate score that has has the current ply subtracted or added to force quick finishes gets get
// ply added/subtracted again so that the result can be used in different positions
[[nodiscard]] Value mate_score_to_tt(Value score, usize search_depth) {
    int s = int(score);
    if (s >= int(MATE_SCORE_THRESHOLD)) {
        s += int(search_depth);
    } else if (s <= -int(MATE_SCORE_THRESHOLD)) {
        s -= int(search_depth);
    }
    return Value(std::clamp(s, int(MIN_SCORE), int(MAX_SCORE)));
}

// Any mate score has to get it's ply subtracted/added again because to force quick finishes, see
// mate_score_to_tt
[[nodiscard]] Value mate_score_from_tt(Value score, usize search_depth) {
    int s = int(score);
    if (s >= int(MATE_SCORE_THRESHOLD)) {
        s -= int(search_depth);
    } else if (s <= -int(MATE_SCORE_THRESHOLD)) {
        s += int(search_depth);
    }
    return Value(std::clamp(s, int(MIN_SCORE), int(MAX_SCORE)));
}

struct KillerTable {
    std::array<std::array<Action, KILLERS_PER_PLY>, MAX_SEARCH_DEPTH> moves;

    KillerTable() {
        clear();
    }

    void clear() {
        for (auto& ply_moves : moves) {
            ply_moves.fill(Action());
        }
    }

    void store(usize ply, Action action) {
        if (ply >= moves.size() || action.kind == ActionKind::PASS) {
            return;
        }
        for (Action killer : moves[ply]) {
            if (killer == action) {
                return;
            }
        }
        for (usize i = KILLERS_PER_PLY - 1; i > 0; --i) {
            moves[ply][i] = moves[ply][i - 1];
        }
        moves[ply][0] = action;
    }
};

[[nodiscard]] bool contains_action(const std::vector<Action>& actions, const Action& action) {
    return std::find(actions.begin(), actions.end(), action) != actions.end();
}

Action get_best_action(Board& board, float time_limit_s, TranspositionTable& TT) {
    const Action action = timed_iterative_deepening(board, time_limit_s, TT);
    const std::vector<Action> valid_actions = get_valid_actions(board);
    if (contains_action(valid_actions, action) || valid_actions.empty()) {
        return action;
    }

    // Should never happen. Re-searching would overrun the time limit, so play the first legal move.
    SPDLOG_ERROR("search returned illegal action {}, playing the first legal action instead",
                 action_debug_string(action));
    return valid_actions.front();
}

Action timed_iterative_deepening(Board& board, float time_limit_s, TranspositionTable& TT) {
    const float safe_time_limit_s = (time_limit_s > 0.0F) ? time_limit_s : 0.0F;
    return iterative_deepening(board, safe_time_limit_s, TT);
}

struct MinimaxSharedData {
    std::chrono::steady_clock::time_point deadline;
    std::vector<std::array<Action, VALID_BUFFER_SIZE>> action_buffers;
    TranspositionTable& TT;
    KillerTable killers;
    // Previous iteration's runner-up root move; tried early at the root of the next iteration
    Action root_second_best;

    bool times_up = false;
};

struct MinimaxData {
    int depth_to_go; // fixed-point quarter-plies, see DEPTH_PLY in search.hpp
    usize search_depth;
    usize q_search_depth;
    // not truly pv, but the first node that was tried from it's parent
    bool is_pv;
    Value alpha = MIN_SCORE;
    Value beta = MAX_SCORE;
    bool previous_move_was_null = false;
};

struct MinimaxOutput {
    Action best_action;
    Value best_score;
};

struct PvStore {
    std::array<ActionCompact, MAX_SEARCH_DEPTH> table;

    PvStore() {
        table.fill(Action().to_compact());
    }

    void clear() {
        table.fill(Action().to_compact());
    }
};

bool times_up(std::chrono::time_point<std::chrono::steady_clock> deadline) {
    return std::chrono::steady_clock::now() >= deadline;
}

std::string principal_variation_from_tt(Board board, TranspositionTable& TT, bool final_iteration) {
    std::array<Action, VALID_BUFFER_SIZE> legal_actions{};
    std::string pv;

    int moves_done = 0;

    for (int ply = 0; ply < MAX_SEARCH_DEPTH && !board.gameover; ++ply) {
        ProbeResult res = TT.probe(board.full_hash());
        if (!res.hit) {
            break;
        }

        const Action action = res.data.action;
        if (action.kind == ActionKind::PASS) {
            break;
        }
        get_valid_actions_into(board, legal_actions);
        bool is_legal = false;
        for (usize action_i = 0; action_i < board.action_index; ++action_i) {
            if (legal_actions[action_i] == action) {
                is_legal = true;
                break;
            }
        }
        if (!is_legal) {
            SPDLOG_WARN("stopping PV at ply {}: illegal TT action {}", ply,
                        action_debug_string(action));
            break;
        }

        const std::string move_string = move_string_from_action(board, action);
        moves_done += 1;
        if (!board.do_action(action)) {
            SPDLOG_WARN("stopping PV at ply {}: unable to apply TT action {}", ply,
                        action_debug_string(action));
            break;
        }

        if (!pv.empty()) {
            pv += " -> ";
        }
        pv += move_string;
    }
    // The value here should be equal to the final score
    SPDLOG_INFO("Board value at PV end = {}",
                (1 - 2 * (moves_done % 2 == 1)) * evaluate_board(board, 0));
    if (final_iteration) {
        print_board_visual(board);
    }
    for (int i = 0; i < moves_done; i++) {
        board.undo();
    }

    return pv.empty() ? "(empty)" : pv;
}

MinimaxOutput minimax(Board& board, MinimaxData d, MinimaxSharedData& shared_data) {

    // Qsearch cap grows with search depth: starts at MAX_Q_SEARCH_DEPTH, +1 every 6
    // plies past depth 2 (cap 2 at depth 8, 3 at 14, 4 at 20, ...).
    // NOTE: cast to int before subtracting — search_depth is usize (unsigned), so
    // search_depth - 2 at search_depth < 2 would underflow to a huge value.
    if (d.q_search_depth >=
            usize(int(MAX_Q_SEARCH_DEPTH) +
                  (int(d.search_depth) - 2 > 0 ? (int(d.search_depth) - 2) / 6 : 0)) ||
        board.gameover) {
        return MinimaxOutput{Action(), evaluate_board(board, d.search_depth + d.q_search_depth)};
    }
    i16 score_this_lvl = MIN_SCORE;
    if (d.depth_to_go < DEPTH_PLY) {
        Value best_value = evaluate_board(board, d.search_depth + d.q_search_depth);
        if (best_value >= d.beta) {
            return MinimaxOutput{Action(), best_value};
        }
        // Stand-pat is the floor at qsearch leaves: even if every noisy move scores
        // worse, the side to move can always achieve at least the static eval.
        score_this_lvl = best_value;
        if (best_value > d.alpha) {
            d.alpha = best_value;
        }
    }

    u64 curr_hash = board.full_hash();
    ProbeResult res = shared_data.TT.probe(curr_hash);
    Action TTaction = Action();
    // if the hash was not found we don't care, but we can overwrite at the end of the function
    if (res.hit) {
        TTaction = res.data.action;
        // Mate scores are stored relative to the root, convert to this node's perspective
        const Value tt_score = mate_score_from_tt(res.data.score, d.search_depth);
        // if the hit was deep enough then we can use the score for a direct result or alpha/beta
        // update, depending on the bound type
        // Never cut off at the root (search_depth == 0) so we always return a move that was
        // searched in this position, even if the TT hit is a hash collision.
        if (d.search_depth != 0 && res.data.depth >= d.depth_to_go) {
            if (res.data.bound == Bound::EXACT) {
                return {.best_action = res.data.action, .best_score = tt_score};
            } else if (res.data.bound == Bound::UPPER_BOUND) {
                if (tt_score < d.beta) {
                    d.beta = tt_score;
                }
            } else if (res.data.bound == Bound::LOWER_BOUND) {
                if (tt_score > d.alpha) {
                    d.alpha = tt_score;
                }
            }
            // since we updated alpha, we may be able to return early
            if (d.alpha >= d.beta) {
                return {.best_action = res.data.action, .best_score = tt_score};
            }
        }
    }
    // some condition on when to do this:
    if (!d.is_pv && d.depth_to_go >= 3 * DEPTH_PLY) {
        board.do_action(Action());
        MinimaxData null_data = d;
        null_data.alpha = -1 * d.beta;
        null_data.beta = -1 * (d.beta - 1);
        null_data.depth_to_go -= 3 * DEPTH_PLY;
        null_data.is_pv = false;
        null_data.search_depth += 1;
        Value value = -1 * minimax(board, null_data, shared_data).best_score;
        board.undo();
        if (shared_data.times_up) {
            return {.best_action = Action(), .best_score = 0};
        }
        if (value >= d.beta) {
            return {.best_action = Action(), .best_score = value};
        }
    }

    Action best_action_this_lvl = Action();

    if (!shared_data.times_up && times_up(shared_data.deadline)) {
        shared_data.times_up = true;
    }
    if (shared_data.times_up) {
        // Callers discard this result.
        return {.best_action = Action(), .best_score = 0};
    }

    i16 starting_alpha = d.alpha;

    // TODO: We only need to generate this if the TT and killer moves yield nothing.
    auto& buffer = shared_data.action_buffers[d.search_depth + d.q_search_depth];
    get_valid_actions_into(board, buffer, /*only_noisy=*/d.depth_to_go < DEPTH_PLY);
    const usize action_count = board.action_index;

    bool has_legal_TTaction = false;
    if (res.hit && TTaction.kind != ActionKind::PASS) {
        for (usize action_i = 0; action_i < action_count; action_i++) {
            if (buffer[action_i] == TTaction) {
                has_legal_TTaction = true;
                break;
            }
        }
    }
    usize next_action_index = 0;
    auto prioritize_action = [&](Action candidate) {
        if (candidate.kind == ActionKind::PASS) {
            return;
        }
        for (usize action_i = next_action_index; action_i < action_count; ++action_i) {
            if (buffer[action_i] == candidate) {
                std::swap(buffer[next_action_index], buffer[action_i]);
                ++next_action_index;
                return;
            }
        }
    };
    if (has_legal_TTaction) {
        prioritize_action(TTaction);
    }
    // At the root, also try last iteration's second best move early, not just the best one
    if (d.search_depth == 0) {
        prioritize_action(shared_data.root_second_best);
    }
    if (!d.is_pv && d.search_depth < shared_data.killers.moves.size()) {
        for (Action killer : shared_data.killers.moves[d.search_depth]) {
            prioritize_action(killer);
        }
    }

    bool first_searched_action = true;
    const lmr_experiment::Variant lmr_variant = lmr_experiment::selected_variant();
    for (usize action_i = 0; action_i < action_count; action_i++) {
        const Action action = buffer[action_i];

        // At qsearch leaves (depth_to_go < DEPTH_PLY) the noisy filter can leave the
        // action list empty, in which case move generation appends a PASS. That PASS is
        // not a legal move here — quiet moves exist, the filter just hid them. Searching
        // it would let the side to move skip their move and hand the opponent a free
        // tempo, so skip it and fall back to the stand-pat score.
        if (d.depth_to_go < DEPTH_PLY && action.kind == ActionKind::PASS) {
            continue;
        }

        if (!board.do_action(action)) {
            SPDLOG_DEBUG("err: unable to do action {}", action_debug_string(action));
            print_board_visual(board);
            continue;
        }

        MinimaxData new_data = d;
        new_data.alpha = -1 * d.beta;
        new_data.beta = -1 * d.alpha;
        bool late_move_reduction_active = false;
        if (new_data.depth_to_go < DEPTH_PLY) {
            new_data.q_search_depth += 1;
        } else {
            // LMR experiment: late moves (prioritized buffer index > 5) below the
            // depth threshold are searched shallower, unless the active variant
            // protects this move (board is the post-move state here). The early
            // variant lowers the threshold from > 3 plies to > 2 plies.
            const int depth_threshold =
                lmr_variant == lmr_experiment::Variant::Early ? 2 * DEPTH_PLY : 3 * DEPTH_PLY;
            bool reduce = action_i > 5 && new_data.depth_to_go > depth_threshold;
            if (reduce) {
                using lmr_experiment::Variant;
                switch (lmr_variant) {
                case Variant::Simple:
                case Variant::NoBeta:
                case Variant::Half:
                case Variant::ThreeQuarter:
                case Variant::TwoAndAHalf:
                case Variant::Early:
                    break;
                case Variant::Loop:
                    reduce = !lmr_experiment::creates_loop(
                        lmr_experiment::occupied_neigh_mask(board, action.to));
                    break;
                case Variant::Elbow: {
                    // Exactly 3 occupied neighbors, all sequential on the ring.
                    const u8 mask = lmr_experiment::occupied_neigh_mask(board, action.to);
                    reduce = !(std::popcount(mask) == 3 &&
                               lmr_experiment::has_consecutive_run(mask, 3));
                    break;
                }
                case Variant::Notch: {
                    const u8 mask = lmr_experiment::occupied_neigh_mask(board, action.to);
                    reduce = !(std::popcount(mask) >= 2 && !lmr_experiment::creates_loop(mask));
                    break;
                }
                case Variant::BugPlace:
                    reduce = !lmr_experiment::is_mobility_placement(action);
                    break;
                case Variant::AllPlace:
                    reduce = action.kind != ActionKind::PLACEMENT;
                    break;
                case Variant::NoPv:
                    reduce = !d.is_pv;
                    break;
                case Variant::QueenAdj:
                    reduce = !lmr_experiment::lands_on_or_next_to(
                        action, lmr_experiment::defender_queen_loc(board));
                    break;
                case Variant::EqClose: {
                    const int queen_loc = lmr_experiment::defender_queen_loc(board);
                    reduce = !(queen_loc >= 0 &&
                               lmr_experiment::free_neighbor_count(board, queen_loc) <= 2);
                    break;
                }
                case Variant::MqClose: {
                    const int queen_loc = lmr_experiment::mover_queen_loc(board);
                    reduce = !(queen_loc >= 0 &&
                               lmr_experiment::free_neighbor_count(board, queen_loc) <= 2);
                    break;
                }
                case Variant::NoClimb:
                    reduce = action.kind != ActionKind::CLIMB;
                    break;
                case Variant::Combo: {
                    // allplace + eqclose: full depth for any placement, and when
                    // the defender's queen is placed with <= 2 free neighbors.
                    const bool placement = action.kind == ActionKind::PLACEMENT;
                    const int queen_loc = lmr_experiment::defender_queen_loc(board);
                    const bool eq_close = queen_loc >= 0 &&
                                          lmr_experiment::free_neighbor_count(board, queen_loc) <= 2;
                    reduce = !placement && !eq_close;
                    break;
                }
                }
            }
            if (reduce) {
                // Reduction cost in quarter-plies: the simple baseline and the
                // condition variants reduce by a full extra ply (2 plies total);
                // the fractional variants reduce depth_to_go itself by 1.5 / 1.75
                // plies, so the fractions accumulate along the search path.
                int cost = 2 * DEPTH_PLY;
                if (lmr_variant == lmr_experiment::Variant::Half) {
                    cost = 6; // 1.5 plies
                } else if (lmr_variant == lmr_experiment::Variant::ThreeQuarter) {
                    cost = 7; // 1.75 plies
                } else if (lmr_variant == lmr_experiment::Variant::TwoAndAHalf) {
                    cost = 10; // 2.5 plies (1.5 extra)
                }
                new_data.depth_to_go -= cost;
                new_data.search_depth += 1;
                late_move_reduction_active = true;
            } else {
                new_data.depth_to_go -= DEPTH_PLY;
                new_data.search_depth += 1;
            }
        }
        new_data.is_pv = d.is_pv && first_searched_action;
        // multiply minimax return and switch alpha/beta around because minimax computes score
        // for the current player (and the current player just switched bc of do action)
        i16 new_score = -1 * minimax(board, new_data, shared_data).best_score;
        if (new_score > d.alpha && late_move_reduction_active) {
            // The reduced search failed high: re-search this move at full depth.
            // nobeta variant: a reduced score that already beats beta cuts the node
            // off anyway, so skip the verification re-search there (trades the
            // soundness of the bound for speed — experiment).
            if (lmr_variant != lmr_experiment::Variant::NoBeta || new_score < d.beta) {
                new_data.depth_to_go = d.depth_to_go - DEPTH_PLY;
                new_score = -1 * minimax(board, new_data, shared_data).best_score;
            }
        }

        if (!board.undo()) {
            shared_data.times_up = true;
            SPDLOG_DEBUG("err: unable to undo action {}", action_debug_string(action));
            print_board_visual(board);
            break;
        }

        // An interrupted subtree's score is unreliable; keep only fully searched moves.
        if (shared_data.times_up) {
            return MinimaxOutput{best_action_this_lvl, score_this_lvl};
        }

        first_searched_action = false;
        if (new_score > score_this_lvl) {
            score_this_lvl = new_score;
            best_action_this_lvl = action;

            if (score_this_lvl > d.alpha) {
                d.alpha = score_this_lvl;
            }
        }

        if (d.beta <= d.alpha) {
            if (!d.is_pv) {
                shared_data.killers.store(d.search_depth, action);
            }
            break;
        }
    }
    Bound bound;
    if (score_this_lvl <= starting_alpha) {
        bound = Bound::UPPER_BOUND;
    } else if (score_this_lvl >= d.beta) {
        bound = Bound::LOWER_BOUND;
    } else {
        bound = Bound::EXACT;
    }
    // Deeper qsearch results are incomplete because of limited move generation.
    if (should_store_tt_result(d.depth_to_go, d.q_search_depth)) {
        res.entry.overwrite_if_better(
            TTData{
                .action = best_action_this_lvl,
                .key = u16(curr_hash >> (64 - 16)),
                .score = mate_score_to_tt(score_this_lvl, d.search_depth),
                .depth = u8(std::min(d.depth_to_go, 255)), // quarter-plies, clamped to u8
                .generation = shared_data.TT.generation,
                .bound = bound,
                .pv = d.is_pv,
            },
            shared_data.TT.generation);
    }
    return MinimaxOutput{best_action_this_lvl, score_this_lvl};
}

Action iterative_deepening(Board& board, float time_limit_s, TranspositionTable& TT) {
    TT.new_search();
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<float>(time_limit_s));

    Action best_action = Action();
    Action second_best_action = Action();
    [[maybe_unused]] Value best_score = MIN_SCORE;

    MinimaxSharedData shared_data = MinimaxSharedData{
        .deadline = deadline,
        .action_buffers = std::vector<std::array<Action, VALID_BUFFER_SIZE>>(MAX_SEARCH_DEPTH +
                                                                             MAX_Q_SEARCH_DEPTH),
        .TT = TT,
        .killers = {},
        .root_second_best = Action(),
    };

    MinimaxOutput output;
    for (int root_depth = 1; true; root_depth++) {
        shared_data.killers.clear();
        shared_data.root_second_best = second_best_action;
        Value score_so_far = 0;
        if (best_score == MIN_SCORE) {
            const ProbeResult root_tt = TT.probe(board.full_hash());
            if (root_tt.hit && root_tt.data.bound == Bound::EXACT) {
                score_so_far = root_tt.data.score;
            }
        } else {
            score_so_far = best_score;
        }

        // TODO: when search is stable, re-evaluatie the performance of the aspiration windows
        Value delta = AspirationConfig::start_spread;
        Value alpha = Value(std::max(score_so_far - delta, int(MIN_SCORE)));
        Value beta = Value(std::min(score_so_far + delta, int(MAX_SCORE)));

        bool exact_result = false;
        while (true) {
            int actual_depth = root_depth;

            MinimaxData data = MinimaxData{.depth_to_go = actual_depth * DEPTH_PLY,
                                           .search_depth = 0u,
                                           .q_search_depth = 0u,
                                           .is_pv = true,
                                           .alpha = alpha,
                                           .beta = beta};

            output = minimax(board, data, shared_data);

            if (shared_data.times_up or times_up(deadline)) {
                break;
            }

            SPDLOG_TRACE("aspiration search with [{}, {}] returned {}", alpha, beta,
                         output.best_score);
            if (output.best_score <= data.alpha) {
                // Fail low, all moves score at most alpha, an upper bound, we need to find the real
                // value so we need to search the position again with a new bound
                beta = Value(std::min(alpha + delta, int(beta)));
                alpha = Value(std::max(output.best_score - int(delta), int(MIN_SCORE)));
                SPDLOG_TRACE("aspiration fail low, re-search with [{}, {}]", alpha, beta);
            } else if (output.best_score >= data.beta) {
                // some score is at least beta, a lower bound
                // we need to confirm the bound, so we widen the search
                alpha = Value(std::max(beta - delta, int(alpha)));
                beta = Value(std::min(output.best_score + delta, int(MAX_SCORE)));
                // Since we don't really care about the exact value we can lower the search depth
                SPDLOG_TRACE("aspiration fail high, re-search with [{}, {}]", alpha, beta);
            } else {
                exact_result = true;
                break;
            }
            delta = next_aspiration_delta(delta);
            SPDLOG_TRACE("updating delta to {}", delta);
        }

        // MIN_SCORE means the deadline hit before any root move finished.
        if ((!shared_data.times_up || output.best_score != MIN_SCORE) && exact_result) {
            SPDLOG_TRACE("updating best action and best score to {}, {}",
                         move_string_from_action(board, output.best_action), output.best_score);
            if (output.best_action != best_action && best_action.kind != ActionKind::PASS) {
                // The move that was best until now becomes the second best
                second_best_action = best_action;
            }
            best_action = output.best_action;
            best_score = output.best_score;
        }

        bool final_iteration = false;
        if (shared_data.times_up or times_up(deadline)) {
            final_iteration = true;
        }
        SPDLOG_INFO("iterative deepening {}, best action {}, best_score {}", root_depth,
                    move_string_from_action(board, best_action), best_score);
        SPDLOG_INFO("PV: {}", principal_variation_from_tt(board, TT, final_iteration));

        if (final_iteration) {
            break;
        }
    }
    SPDLOG_INFO("best score = {}", best_score);
    SPDLOG_TRACE(
        "time over limit {}",
        std::chrono::duration<double>(std::chrono::steady_clock::now() - deadline).count());
    SPDLOG_TRACE(
        "thought for {}",
        std::chrono::duration<double>(std::chrono::steady_clock::now() - deadline).count() +
            time_limit_s);
    SPDLOG_INFO("best action = {}", move_string_from_action(board, best_action));
    SPDLOG_INFO("transposition table fullness: {:.3f} permille", TT.fullness_permille());
    return best_action;
}

} // namespace intsect