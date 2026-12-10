using Intsect
using PProf: PProf
using Profile: Profile

time_limit = 0.05
debug = false
full_debug = false

Arenant.run_arena(; debug=debug, time_limit_s=time_limit, full_debug=full_debug, results_path="./arenant_results.txt")

# Profile.clear()
# Profile.@profile Arenant.run_arena(; debug=debug, time_limit_s=time_limit, full_debug=full_debug)
# PProf.pprof()


# Arenant.play_one_match(
#     Arenant.parse_engine_entry("source"),
#     Arenant.parse_engine_entry("..\\intsect-cpp\\build\\fast\\intsect-cli\\intsect-cli.exe"),
#     time_limit;
#     starting_position=raw"wL;bL wL-;wA1 -wL;bQ bL\;wQ \wL;bP bQ-;wA1 /bQ;bA1 bP/",
#     debug=debug,
# )