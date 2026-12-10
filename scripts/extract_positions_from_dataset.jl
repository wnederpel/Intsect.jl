#!/usr/bin/env julia
# Extract 1000 random unique 10-move starting positions from the hive games dataset.
# Filters out games that end quickly (< 20 plies total).
# Filters out positions with early Queen placement (invalid in Hive).
# Writes only the 1000 new positions to starting_positions.txt.

using Random

const DATASET_PATH = joinpath(@__DIR__, "..", "intsect-cpp", "intsect-data", "positions", "dataset.csv")
const OUTPUT_PATH = joinpath(@__DIR__, "..", "starting_positions.txt")

const MIN_TOTAL_PLIES = 20
const MOVES_PER_PLAYER = 5
const TOTAL_MOVES = MOVES_PER_PLAYER * 2  # 10 plies
const NUM_NEW_POSITIONS = 1000

function parse_csv_line(line::String)
    line = strip(line)
    isempty(line) && return nothing
    line[1] != '"' && return nothing
    close_idx = findnext('"', line, 2)
    close_idx === nothing && return nothing
    uhp = line[2:close_idx-1]
    rest = strip(line[close_idx+1:end])
    startswith(rest, ",") || return nothing
    rest = rest[2:end]
    fields = split(rest, ",")
    length(fields) >= 3 || return nothing
    return (uhp, strip(fields[1]), strip(fields[2]), strip(fields[3]))
end

# Check if a position has an early Queen placement (invalid in Hive).
# Queen cannot be placed on moves 1-6 (plies 1-6 = first 3 moves per player).
function has_early_queen(moves)
    for i in 1:min(6, length(moves))
        move = moves[i]
        # A placement of Queen looks like "wQ" or "wQ <placement>" (first move)
        # or "bQ" or "bQ <placement>"
        # A movement of Queen looks like "wQ <from>\<to>" or similar
        # We only care about PLACEMENTS of Queen, not movements.
        # Queen placement: the move starts with wQ or bQ and is a placement.
        # A placement has at most one space (piece + placement direction).
        # A movement has the piece name followed by a location and direction.
        # Simple heuristic: if the move is exactly "wQ" or "bQ", it's a placement.
        # If the move starts with "wQ " or "bQ ", check if it's a placement or movement.
        # Placement: "wQ bA1" or "wQ \bA1" etc. (piece + reference tile + direction)
        # Movement: "wQ bA1\bM" (piece + from-location + direction + to-location)
        # Distinguish: placement has exactly 1 space, movement has the piece at a board location.
        # Simplest: Queen cannot be placed on plies 1-6. In the dataset, Queen placements
        # in early plies would appear as "wQ" (first move) or "bQ <something>" (placement).
        # For moves 3-6, a Queen placement would be "wQ <ref><dir>" or "bQ <ref><dir>".
        # A Queen movement would be "wQ <from><dir>" where <from> is a tile on the board.
        # Since we can't easily distinguish without board state, just check plies 1-2
        # (first move for each player) where Queen placement is definitely invalid.
        if i == 1 && move == "wQ"
            return true
        end
        if i == 2 && (move == "bQ" || startswith(move, "bQ "))
            # Black's first move placing Queen - invalid
            # But "bQ <something>" could be a movement if bQ is already on board.
            # On move 2, bQ can't be on board yet, so any bQ move is a placement.
            return true
        end
    end
    return false
end

function main()
    # Read existing positions (to exclude duplicates)
    existing_set = Set{String}()
    if isfile(OUTPUT_PATH)
        for line in eachline(OUTPUT_PATH)
            line = strip(line)
            if !isempty(line)
                push!(existing_set, line)
            end
        end
    end
    println("Existing positions (to exclude): $(length(existing_set))")

    # Extract unique 10-move positions from dataset
    new_positions = Set{String}()
    skipped_short = 0
    skipped_queen = 0
    parsed = 0
    total_games = 0

    for line in eachline(DATASET_PATH)
        total_games += 1
        total_games == 1 && continue  # skip header

        parsed_line = parse_csv_line(line)
        parsed_line === nothing && continue
        uhp, _pw, _pb, _winner = parsed_line

        parts = split(uhp, ";")
        length(parts) >= 4 || continue

        m = match(r"\[(\d+)\]", parts[3])
        m === nothing && continue
        total_plies = parse(Int, m.captures[1])

        total_plies < MIN_TOTAL_PLIES && (skipped_short += 1; continue)

        moves = parts[4:end]
        length(moves) < TOTAL_MOVES && continue

        parsed += 1

        # Filter: no early Queen placement
        if has_early_queen(moves[1:TOTAL_MOVES])
            skipped_queen += 1
            continue
        end

        pos = join(moves[1:TOTAL_MOVES], ";")
        if !(pos in existing_set)
            push!(new_positions, pos)
        end
    end

    println("Dataset: $total_games games, $parsed passed ply filter, $skipped_short too short")
    println("Skipped (early Queen placement): $skipped_queen")
    println("Unique new positions available: $(length(new_positions))")

    # Randomly sample NUM_NEW_POSITIONS
    available = collect(new_positions)
    n_to_take = min(NUM_NEW_POSITIONS, length(available))
    sampled = Random.shuffle(available)[1:n_to_take]
    println("Sampled $n_to_take new positions")

    # Write only the new positions
    open(OUTPUT_PATH, "w") do io
        for pos in sampled
            println(io, pos)
        end
    end
    println("Written $n_to_take positions to $OUTPUT_PATH")

    # Verify
    final_count = 0
    for line in eachline(OUTPUT_PATH)
        !isempty(strip(line)) && (final_count += 1)
    end
    println("Verified: $final_count positions in file")
end

main()
