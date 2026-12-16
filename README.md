# Intsect

Welcome to Intsect! 

This is a hobby project with the aim to create the best hive bot yet.

This README is to be expanded. The current code in development is in intsect-cpp/

## CI

CI (`.github/workflows/ci.yml`) is Julia-free: it compiles `intsect-cpp/`, runs its
test suite on Ubuntu and Windows, then runs the C++ arenant (`intsect-arenant`)
pitting the freshly built engine against the latest released engine stored in
`engines/` (highest `intsect-cli-<version>.exe`). Results are printed and uploaded
as the `arenant-results` artifact (report-only, the job does not gate on the score).

