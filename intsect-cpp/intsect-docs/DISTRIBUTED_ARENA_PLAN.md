# Distributed Arena — Master/Worker Home Cluster

Status: **stage 1 implemented (2026-12-23, simplified 2026-12-24), integration
testing on the real home machines remaining** — work branch
`vibe/distributed-arena-impl` (branched from `main`, which already has the
parallel arenant `--jobs`).

Implemented:
- Arenant `--format text|jsonl` and `--slice I/N` (§7.1) with unit tests;
  default invocation verified unchanged against `main` (sequential output
  byte-identical; parallel identical modulo pre-existing completion-order
  nondeterminism). Commit `5ea08b7`.
- Master orchestrator `arena-master.py` (§7.2) at the repo root — script
  content reviewed with the owner; the desktop approval flow blocked the
  agent's write attempts (no confirmation prompt ever surfaced), so the file
  was saved from the reviewed chat copy. Syntax-checked (AST parse), not yet
  run against real workers.
- `hosts.txt` and `engines/cluster-engines.yaml` templates, `.gitignore` entries
  for runtime artifacts, README section "Running a home cluster" (incl. the
  manual WSL engine-build commands), `DISTRIBUTED_ARENA_WORKER_SETUP.md`
  (§7.4/§7.6).
- Simplifications by owner decision 2026-12-24 (recorded in §6): cross-run dedup
  removed; engines file takes plain paths only (`current`/`ref:` removed, owner
  builds Linux engines manually in WSL); the master auto-builds only the worker
  arenant. Commits `d9e74b8`, `<this commit>`.

Remaining acceptance (§8): run on the real home machines — dead host skipped,
live checkpoints, final report equals the streamed lines, killed worker yields
an incomplete-slice report; a failed run is recomputed in full (no cross-run
dedup, owner decision 2026-12-24).

Date: 2026-12-23. Owner: Wolf. Owner rulings recorded 2026-12-23 (§6).

## 1. Goal (owner's vision, paraphrased)

Machines at home stay online. When the owner runs the arena on the master machine, it
discovers which workers are reachable, pushes the code/bundle to them, launches the
arenant on each, and receives **intermediate results as they come**, ending in a merged
final report. Manual per-machine work should be near zero beyond a one-time SSH setup.
The owner develops on Windows; workers should be clean Linux installs (less background
jitter than aged Windows installs, more representative and comparable across machines).

## 2. Context and hard constraints (established in prior sessions — do not reopen)

- The arenant (`intsect-cpp/intsect-arenant/`) runs faceoffs sequentially; games within
  a faceoff run on a `--jobs N` worker pool (default 4) since `vibe/parallel-arena-4-threads`.
- Engine and arenant are cross-platform C++23 (CI builds Ubuntu + Windows).
- **Matches must use release-built engines**: debug/`fast` (RelWithDebInfo) builds compile
  in TRACE-level logging that scans the full 512 MB TT after every move — a constant
  ~43 ms overshoot per move (release measured exact: 0.000 s overshoot at 0.01–0.5 s
  limits). See `.vibe/skills/engine-perf/SKILL.md` §6.
- Core budget per machine: `jobs × engine search threads ≤ physical cores` (the two
  engines within one game take turns, so at most `jobs` engines search concurrently).
- Match statistics: report score %, draws, errors, and LOS/SPRT per pairing; colors are
  swapped (the arenant plays both reps); openings varied (positions file).
- Test-engine naming: binaries placed in `engines/` must include `test` in the file name.
- **CI compatibility (owner requirement, 2026-12-23)**: CI runs the arenant with no
  `--format`/`--slice` and has no access to the home workers — default behavior must stay
  byte-identical and nothing in the cluster may be required for CI to pass.
- **Worker security (owner requirement, 2026-12-23)**: the workers are generic home
  machines — LAN only, SSH keys, no services beyond `sshd`, keep them patched (extends D11).

## 3. Non-goals for stage 1

- No worker daemon/agent software beyond `sshd`; no message queues, databases, or web
  dashboard. Home LAN only, trusted machines, SSH keys.
- No Windows workers yet (stage 2, §9). No mDNS/zero-config discovery yet (static hosts
  file). No live dashboard — streamed console checkpoints + final report file.

## 4. Architecture

```
Windows master (owner's dev machine)                  Linux workers (clean Ubuntu installs)
├── arena-master.py (Python 3 at repo root +           ├── sshd only (one-time:
│   Windows built-in OpenSSH client)                       sudo apt install openssh-server,
├── hosts.txt (worker addresses)                            ssh-copy-id from master)
├── bundle cache bundles/<source-hash>/linux/            ├── receive bundle via scp
│   (Linux binaries produced on master via WSL)          ├── run: intsect-arenant --slice i/n
├── WSL used ONLY to produce the Linux bundle                --format jsonl --jobs <n>
│   (incremental build in the WSL filesystem, NOT        └── stream one JSONL line per game
│   /mnt/c — much faster; build dir separate from            over ssh stdout
│   the Windows build to avoid CMake cache conflicts)
└── ssh/scp: discover → deploy → launch → stream ──▶ ────┘
    master aggregates live, prints a checkpoint every jobs*5 games,
    writes a merged .txt final report (score %, LOS per pairing)
```

Flow per arena run:

1. Read `hosts.txt`; SSH reachability check per host
   (`ssh -o BatchMode=yes -o ConnectTimeout=5 host true`); unreachable → skip with a warning.
2. Detect worker OS (`uname`); stage 1 asserts Linux. A dual-boot machine reports whichever
   OS is currently booted and is treated as that OS's worker.
3. Ensure the bundle (ruling O4): always run the incremental build in one persistent WSL
   build directory (`wsl -e bash -c '...'`, source rsynced into the WSL filesystem e.g.
   `~/arena-build`, build dir separate from the Windows build) — Ninja no-ops in ~1 s when
   nothing changed. There is no need to store the package for future re-runs until there is new evidence. Package `intsect-cli`, `intsect-arenant`, a generated `engines.yaml`
   (absolute worker-side paths), and `starting_positions.txt`.
4. `scp` the bundle to each reachable worker (e.g. `~/arena/`).
5. Launch on worker *i* of *n*:
   `ssh host 'cd ~/arena && ./intsect-arenant --engines-file engines.yaml --positions-file starting_positions.txt --slice i/n --format jsonl --jobs <n> --time-limit 0.05'`
   — stdout streams JSONL lines back over the SSH channel.
6. Master parses the stream live: aggregate per pairing, print a checkpoint every
   `jobs * 5` completed games (ruling O1), and at the end write the merged report plus a
   list of incomplete slices (workers that died mid-run).
7. Game identity: (engine pairing, position index, rep, color assignment).
   JSONL line order is completion order — nondeterministic under `--jobs > 1`;
   consumers must key on game identity, never on line order. (Cross-run dedup
   removed by owner decision 2026-12-24 — see §6.)

## 5. Design decisions (made with the owner — do not reopen without reason)

- **D1. SSH is the entire worker infrastructure.** No daemon, no agent, no extra ports.
  One-time per worker: `sudo apt install openssh-server` + `ssh-copy-id` from the master.
- **D2. Discovery = static `hosts.txt` + reachability check.** mDNS/Avahi zero-config
  deferred to stage 2+.
- **D3. Master = Windows dev machine** (orchestration only: Python + the OpenSSH client
  Windows ships with). **Workers = clean Ubuntu installs** (owner preference: less bloat,
  less jitter, comparable across machines). Windows .exe on Linux is a non-starter; Wine
  is rejected for benchmarks.
- **D4. The Linux bundle is produced on the master via WSL.** Build inside the WSL
  filesystem (not `/mnt/c` — much faster) in one persistent build directory separate from
  the Windows build; the incremental build no-ops when nothing changed (ruling O4).
  At packaging time the bundle is copied to `bundles/<source-hash>/linux/` for version
  identity and instant old-version re-runs.
- **D5. Results format: per-game JSONL** (`--format jsonl`) streamed over ssh stdout;
  master-side aggregation and checkpointing. The text RESULTS block remains the default.
- **D6. Slicing via a new arenant option `--slice i/n`** (strided: play positions where
  `index mod n == i`) — no slice files anywhere.
- **D7. Every worker plays every engine pairing; only positions are sliced** — hardware
  speed differences then bias all pairings equally and average out.
- **D8. Fixed time limit per run** (e.g. 0.05 s), release builds only. Record a per-worker
  perft benchmark (nodes/sec) once per machine, for comparability context.
- **D9. Old engine versions are shared as git tags/commits, not binaries.** ~~The master
  materializes and caches `bundles/<version>/<os>/` on demand~~ → owner decision
  2026-12-24 (§6): the master no longer builds engines at all; the owner builds Linux
  engines manually in WSL (commands in the README) and points a normal-format engines
  file at the binaries. The released Windows .exe files in `engines/` remain convenience
  artifacts.
- **D10. Failure model**: unreachable at start → skip with warning; dies mid-run → its
  games are lost and reported as an incomplete slice. ~~re-running fills gaps; dedup by
  game identity~~ → removed by owner decision 2026-12-24 (§6): re-running recomputes
  the full match.
- **D11. Security**: home LAN only, SSH key auth, nothing exposed to the internet. The
  workers are generic home machines (owner requirement): no services beyond `sshd`, keep
  them patched.

## 6. Owner rulings (2026-12-23) — the open decisions from the first draft, resolved

- **O1 → checkpoint every `jobs * 5` completed games.** Owner note: workers will likely
  run `--jobs 1` so the engine's (future Lazy SMP) search threads get the whole machine;
  the formula adapts to whatever `--jobs` is used per worker.
- **O2 → Python 3** for the orchestrator.
- **O3 → repo root** (`/arena-master.py`): `intsect-cpp/intsect-tools/` is C++-oriented,
  so a Python tool lives at the root level.
- **O4 → always run the incremental build** in one persistent WSL build directory (Ninja
  no-ops in ~1 s when nothing changed; identical inside WSL); at packaging time copy the
  bundle into `bundles/<source-hash>/linux/` for version identity and instant old-version
  re-runs. No separate rebuild-policy logic.
- **O5 → per run, results are presented as .txt in the current arenant RESULTS-block
  style**; worker→master transport stays JSONL; persistence mirrors the current arenant:
  append to a results .txt file (`--results-path` style) plus log output to the console
  as results come in.
- **O6 → deferred by owner** (SPRT bounds not yet considered): report score %, draws,
  errors and LOS meanwhile; pick concrete bounds later.
- **2026-12-24 → cross-run dedup removed** (owner, during stage-1 review): no
  `.games.jsonl` sidecar, no state between runs; a failed or incomplete run is
  recomputed in full. Simpler over gap-filling for now. This overrides the
  "re-running fills gaps; dedup by game identity" part of D10 below.
- **2026-12-24 → engines file takes plain paths only** (owner, stage-1 review):
  `current`/`ref:` entries removed from `arena-master.py`. The owner builds Linux
  engines manually in WSL (commands documented in the README) and points a
  normal-format engines file at the binaries; every listed binary is deployed to
  every worker. The master auto-builds only the worker **arenant** from the
  working tree (chosen over an `--arenant-path` flag so workers always have
  `--slice`/`--format jsonl`). Overrides D9's master-materializes-refs and
  narrows O4's bundle to the arenant.

## 7. Implementation plan (file by file) — the work item

1. **Arenant extensions** — `intsect-cpp/intsect-arenant/include/intsect_arenant/arenant.hpp`,
   `src/arenant.cpp`, `src/main.cpp`:
   - Add `--format text|jsonl` (default `text`) and `--slice i/n` (default `1/1` = all;
     validate `0 ≤ i < n`).
   - JSONL: one line per completed game with fields `ts`, `engine1`, `engine2`,
     `position_index`, `rep`, `engine1_is_white`, `ok`, `victor` (white/black/draw/none),
     `plies`, `error`. Emitted at game completion on **stdout** (that is what streams over
     ssh). Extend `MatchResult` with a ply count (`play_one_match` already tracks
     `move_number`).
   - Slice: strided selection `position_index % n == i`, applied after `read_positions`
     and `--max-positions` capping.
   - **Regression requirement (owner requirement: CI must keep working unchanged)**:
     default invocation (no `--format`/`--slice`) must produce byte-identical output to
     before the change, in both sequential and `--jobs` modes — CI runs exactly this.
   - Unit tests in `intsect-tests/unit/arenant_test.cpp` for slice selection and JSONL
     line formatting (pure helpers, no processes).
   - Update `intsect-cpp/README.md` options/usage.
2. **Master orchestrator** — Python 3 at repo root (`/arena-master.py`, rulings O2/O3):
   - hosts.txt parsing; reachability checks; OS detection; incremental bundle build via
     `wsl -e bash -c '...'` + hash-stamped packaging (D4/O4); `scp` deploy; `ssh` launch
     with `--slice i/n`; live JSONL parsing of stdout; checkpoint every `jobs * 5` games
     (O1); final merged report as .txt in the current RESULTS-block style with score %,
     draws, errors, LOS per pairing (SPRT bounds deferred, O6); incomplete-slice
     reporting; persistence per O5 (appended results .txt +
     console log as results arrive; no state between runs, owner decision 2026-12-24).
   - Use `subprocess` with the Windows built-in `ssh`/`scp` (`BatchMode=yes`,
     `ConnectTimeout=5`).
3. **Bundle layout**: `<bundle path>/` containing `intsect-cli`,
   `intsect-arenant`, generated `engines.yaml` (absolute worker-side paths),
   `starting_positions.txt`.
4. **Docs**: README section "Running a home cluster" (one-time worker setup, hosts.txt,
   running a match, reading the report); update this document's status to implemented with
   measured notes.
5. Apply the engine-perf skill constraints to every match run: release builds only,
   test-engine naming, SPRT/LOS reporting, per-machine core budget.
6. Present a complete but small .md file on how to setup a linux machine as a worker.

## 8. Testing & acceptance

- `ctest --preset debug` green (skip perft diffs locally); new unit tests for slice
  selection and JSONL formatting.
- Regression: default invocation produces byte-identical output to before the change
  (this is what CI runs — CI has no access to the workers and must keep passing).
- Integration on the real home machines (owner): a dead host in hosts.txt is skipped with
  a warning; checkpoints appear live during the run; the final report equals the sum of
  the streamed game lines; killing a worker mid-run yields an incomplete-slice report;
  re-running recomputes the full match (cross-run dedup removed by owner decision
  2026-12-24).
- Performance sanity: total wall time ≈ the slowest worker's slice time (plus deploy),
  not the sum of all slices.

## 9. Stage 2+ (explicitly out of scope for this work item)

- Add the fully-Windows worker: either `wsl --install` on it and run the same Linux bundle
  via `wsl -e` (keeps one bundle type), or the master additionally builds a native Windows
  bundle and picks per host OS (two bundle types). Owner decides when stage 1 works.
- mDNS/Avahi zero-config discovery; live dashboard; worker pull-based task queue.
- Fixed-depth / fixed-nodes games as a hardware-independent alternative to D8's fixed time.

## 10. References

- `intsect-docs/PARALLEL_ARENANT_PLAN.md` (parallel games, `--jobs`, core budget)
- `intsect-docs/PARALLEL_SEARCH_DESIGN.md` (Lazy SMP — future engine threads interact
  with the per-machine core budget)
- `.vibe/skills/engine-perf/SKILL.md` (release-build rule, time-control policy, SPRT/LOS,
  test-engine naming)
- `.github/workflows/ci.yml` (Ubuntu + Windows build recipes to reuse for the bundle build)
