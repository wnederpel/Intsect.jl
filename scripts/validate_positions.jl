#!/usr/bin/env julia
using Intsect

function main()
    # Suppress error output during validation
    Intsect.SUPPRESS_ACTION_ERROR_OUTPUT[] = true

    lines = readlines(joinpath(@__DIR__, "..", "starting_positions.txt"))
    valid = 0
    invalid = 0
    errors = String[]

    for (i, line) in enumerate(lines)
        pos = strip(line)
        isempty(pos) && continue
        try
            Intsect.from_game_string("Base+MLP;WhiteWins;White[10];$pos")
            valid += 1
        catch e
            invalid += 1
            if length(errors) < 5
                push!(errors, "Line $i: $(first(pos, 80))\n  $(sprint(showerror, e))")
            end
        end
    end

    println("Validated $(length(lines)) positions: $valid valid, $invalid invalid")
    if !isempty(errors)
        println("\nFirst errors:")
        for err in errors
            println(err)
        end
    end
end

main()
