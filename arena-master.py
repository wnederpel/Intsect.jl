#!/usr/bin/env python3
"""arena-master.py — distributed arena master (DISTRIBUTED_ARENA_PLAN.md, stage 1).

Runs the intsect arenant across a home cluster of Linux workers over SSH:
discovers reachable workers from hosts.txt, auto-builds the worker arenant
from the working tree in WSL, deploys it together with the Linux engine
binaries listed in the engines file, launches one sliced arenant per worker
(--slice i/n --format jsonl), aggregating the streamed per-game JSONL lines
live, and writes a merged report in the arenant's RESULTS-block style.

Design decisions implemented here (see
intsect-cpp/intsect-docs/DISTRIBUTED_ARENA_PLAN.md):

  D1/D2  SSH is the entire worker infrastructure; discovery is a static
         hosts.txt plus a reachability check. No daemons, no extra ports.
  D3/D4  The master is the Windows dev machine; the worker arenant is built in
         one persistent WSL directory (incremental; Ninja no-ops when nothing
         changed) and cached under bundles/<source-hash>/linux/.
  D5/D6  Workers stream one JSON line per completed game on stdout; positions
         are sliced strided (index % n == i) via the arenant's --slice.
  D7     Every worker plays every engine pairing; only positions are sliced,
         so hardware speed differences bias all pairings equally.
  D8     Fixed time limit per run, release builds only; a per-worker perft
         benchmark (fixed work) is recorded once per machine for context.
  D9     Old engine versions are built manually in WSL (owner decision
         2026-12-24: ref:/current entries removed; the engines file takes
         plain paths only). The master auto-builds only the worker arenant.
  D10    Unreachable at start -> skip with a warning; dies mid-run -> reported
         as an incomplete slice. Cross-run dedup was removed by owner decision
         (2026-12-24): a failed or incomplete run is recomputed in full.
  D11    Home LAN only, SSH key auth (BatchMode), nothing exposed.
  O1     Console checkpoint every jobs*5 received game lines.
  O4     The incremental WSL build always runs for the working-tree arenant;
         the binary is copied into bundles/<source-hash>/linux/ for identity.
  O5     Persistence mirrors the arenant: a results .txt (RESULTS-block style)
         plus console logging as results arrive. No state is kept between runs.
  O6     Score %, draws, errors and LOS are reported; SPRT bounds deferred.

Engines file (same format as the normal arenant engines file — same YAML
subset, same `intsect:` / `existing_engines:` keys, same faceoff rules).
Every entry is a path to a Linux engine binary readable from this master:
absolute (Windows path or \\\\wsl.localhost\\<distro>\\... UNC path into WSL),
or relative to the engines file's directory (the arenant's resolution rule).
Each listed binary is deployed to every worker. Build the binaries in WSL
yourself — see the README "Running a home cluster" section for the commands.
Special entries (latest, source, current, ref:...) are not supported here.

  intsect:
    - ..\\engines-linux\\intsect-cli-mychange
  existing_engines:
    - ..\\engines-linux\\MzingaEngine

Run it with uv from the repo root (no venv or pip install needed; --with
supplies the PyYAML and pydantic dependencies used for engines-file parsing):

  uv run --with pyyaml --with pydantic arena-master.py --hosts hosts.txt --engines-file engines/cluster-engines.yaml

Requires the Windows OpenSSH client (ssh/scp on PATH) and WSL with clang++,
ninja and cmake (used to auto-build the worker arenant from the working tree).

Status: written but not yet run against real workers (stage-1 integration
testing on the home machines is the remaining acceptance step, plan section 8).
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime
import hashlib
import json
import math
import queue
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import yaml
from pydantic import BaseModel, Field, ValidationError, field_validator

REPO_ROOT = Path(__file__).resolve().parent
BUNDLES_DIR = REPO_ROOT / "bundles"
SSH_OPTS = ["-o", "BatchMode=yes", "-o", "ConnectTimeout=5"]

# Fixed-work perft benchmark (D8). PERFT_NODES is perft(PERFT_DEPTH) from the
# standard start position; re-derive it with a debug build if move generation
# ever changes: printf 'newgame\nperft 6\nquit\n' | intsect-cli (debug build
# prints the node counts; release builds compile the logging out).
PERFT_DEPTH_DEFAULT = 6
PERFT_NODES = {6: 12_219_480}

WSL_SRC_DIR = "$HOME/arena-build/src"  # persistent incremental build (O4)


# ---------------------------------------------------------------------------
# Small utilities
# ---------------------------------------------------------------------------


def log(msg: str) -> None:
    print(msg, flush=True)


def warn(msg: str) -> None:
    print(f"Warning: {msg}", file=sys.stderr, flush=True)


def run(cmd, **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True, **kwargs)


def git(*args: str) -> str:
    r = run(["git", *args], cwd=REPO_ROOT)
    if r.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {r.stderr.strip()}")
    return r.stdout.strip()


def ssh_base(host: str) -> list:
    return ["ssh", *SSH_OPTS, host]


def ssh_run(
    host: str, command: str, timeout: float | None = None
) -> subprocess.CompletedProcess:
    return run([*ssh_base(host), command], timeout=timeout)


def wsl_run(
    command: str, wsl_dist: str | None, stdin=None, timeout: float | None = None
) -> subprocess.CompletedProcess:
    cmd = ["wsl"]
    if wsl_dist:
        cmd += ["-d", wsl_dist]
    cmd += ["-e", "bash", "-c", command]
    return subprocess.run(cmd, stdin=stdin, capture_output=True, timeout=timeout)


def win_to_wsl_path(path: Path) -> str:
    """C:\\x\\y -> /mnt/c/x/y for copying files out of WSL."""
    p = str(path.resolve())
    if len(p) >= 2 and p[1] == ":":
        return "/mnt/" + p[0].lower() + p[2:].replace("\\", "/")
    return p.replace("\\", "/")


def sanitize(name: str) -> str:
    """Make a string safe for use in file names and engine names."""
    return re.sub(r"[^A-Za-z0-9._-]+", "-", name).strip("-")


# ---------------------------------------------------------------------------
# Engines file parsing (same YAML subset as the C++ arenant)
# ---------------------------------------------------------------------------


class EnginesFile(BaseModel):
    """Arenant-format engines file, validated straight from the YAML load.

    Scalar values are normalized to single-element lists and null values to
    empty lists (matching what the old hand-rolled parser accepted); anything
    that is not a list of path strings is rejected with a validation error.
    Unknown keys are ignored, as before.
    """

    intsect: list[str] = Field(default_factory=list)
    existing_engines: list[str] = Field(default_factory=list)

    @field_validator("intsect", "existing_engines", mode="before")
    @classmethod
    def _normalize(cls, value):
        if value is None:
            return []
        if isinstance(value, str):
            return [value]
        return value


def load_engines_file(path: Path) -> EnginesFile:
    """Read and validate an engines file; exits with an error message on failure."""
    try:
        data = yaml.safe_load(path.read_text(encoding="utf-8"))
    except yaml.YAMLError as e:
        raise SystemExit(f"Error: {path} is not valid YAML: {e}")
    try:
        return EnginesFile.model_validate(data or {})
    except ValidationError as e:
        raise SystemExit(f"Error: invalid engines file {path}:\n{e}")


# ---------------------------------------------------------------------------
# Engine installs: what runs on the workers
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class EngineInstall:
    name: str  # engine name on the worker (binary file name, .exe stripped)
    local_binary: Path  # master-side path to the Linux binary; deployed to workers


def resolve_engines(engines_file: Path) -> tuple[list, list]:
    """Parse a normal arenant-format engines file into intsect/existing installs.

    Every entry is a path to a Linux engine binary readable from this master:
    absolute (Windows path or a \\\\wsl.localhost UNC path into WSL), or relative
    to the engines file's directory — the arenant's resolution rule. Special
    entries (latest, source, current, ref:...) are rejected: build the engine
    in WSL and point at the binary (see README "Running a home cluster").
    """
    engines = load_engines_file(engines_file)
    base = engines_file.parent

    def resolve(entry: str) -> EngineInstall:
        entry = entry.strip()
        if entry in ("latest", "source", "current") or entry.startswith("ref:"):
            raise SystemExit(
                f"Error: entry {entry!r} is not a path. Cluster engines files take\n"
                "plain paths to Linux binaries only — build the engine in WSL and\n"
                "point at the binary (see README 'Running a home cluster')."
            )
        if entry.startswith("/") or (
            entry.startswith("\\") and not entry.startswith("\\\\")
        ):
            raise SystemExit(
                f"Error: entry {entry!r} looks like a WSL path, which Windows Python\n"
                "cannot read. Use a UNC path (\\\\wsl.localhost\\<distro>\\...) or copy\n"
                "the binary to a Windows path first."
            )
        p = Path(entry)
        if not p.is_absolute():
            p = base / p
        if not p.is_file():
            raise SystemExit(
                f"Error: engine binary not found: {p} "
                f"(entry {entry!r} in {engines_file})"
            )
        name = p.name
        if name.lower().endswith(".exe"):
            name = name[:-4]  # same name derivation as the arenant
        return EngineInstall(name=name, local_binary=p)

    intsect = [resolve(e) for e in engines.intsect]
    existing = [resolve(e) for e in engines.existing_engines]
    names = [i.name for i in intsect + existing]
    if len(names) != len(set(names)):
        raise SystemExit(
            "Error: duplicate engine file names in the engines file — deployed\n"
            "binaries would collide in the worker's engines/ directory."
        )
    return intsect, existing


def plan_faceoffs(intsect_names: list, existing_names: list) -> list:
    """Mirror of run_arena() in intsect-cpp/intsect-arenant/src/arenant.cpp.

    Each intsect engine plays the next one; the last intsect engine plays every
    existing engine; the runner-up intsect engine also plays every existing
    engine when there is more than one. With no intsect engines, the existing
    engines play each other consecutively.
    """
    faceoffs = []
    if not intsect_names:
        for i in range(len(existing_names) - 1):
            faceoffs.append((existing_names[i], existing_names[i + 1]))
        return faceoffs
    for i in range(len(intsect_names) - 1):
        faceoffs.append((intsect_names[i], intsect_names[i + 1]))
    for existing in existing_names:
        faceoffs.append((intsect_names[-1], existing))
    if len(intsect_names) > 1:
        for existing in existing_names:
            faceoffs.append((intsect_names[-2], existing))
    return faceoffs


# ---------------------------------------------------------------------------
# Worker arenant build via WSL (O4; owner decision 2026-12-24: only the
# arenant is auto-built — engines come from the engines file as plain paths)
# ---------------------------------------------------------------------------


def check_wsl(wsl_dist: str | None) -> None:
    r = wsl_run("true", wsl_dist)
    if r.returncode != 0:
        raise SystemExit(
            "Error: WSL is not available. The Linux bundle is built via WSL (D3/D4).\n"
            "Install WSL and a distro with: sudo apt install clang ninja-build cmake"
        )
    r = wsl_run("command -v cmake clang++ ninja", wsl_dist)
    if r.returncode != 0:
        raise SystemExit(
            "Error: the WSL distro needs cmake, clang++ and ninja for bundle builds.\n"
            "Install them with: sudo apt update && sudo apt install clang ninja-build cmake"
        )


def current_source_hash() -> str:
    """Hash of HEAD + working-tree diff + status, for bundle cache identity.

    Untracked file *contents* are not hashed (only their names via status);
    commit or add files that should influence the bundle identity.
    """
    h = hashlib.sha256()
    h.update(git("rev-parse", "HEAD").encode())
    h.update(git("diff", "HEAD").encode())
    h.update(git("status", "--porcelain").encode())
    return h.hexdigest()[:16]


def wsl_copy_out(wsl_src: str, windows_dst: Path, wsl_dist: str | None) -> None:
    windows_dst.parent.mkdir(parents=True, exist_ok=True)
    r = wsl_run(f'cp "{wsl_src}" "{win_to_wsl_path(windows_dst)}"', wsl_dist)
    if r.returncode != 0:
        raise RuntimeError(f"copying {wsl_src} out of WSL failed: {r.stderr.strip()}")


def build_arenant(wsl_dist: str | None, skip_build: bool) -> tuple:
    """Build the worker arenant from the working tree in the persistent WSL dir.

    Returns (arenant binary, source hash). The incremental build no-ops in
    about a second when nothing changed; the binary is cached under
    bundles/<source-hash>/linux/ for version identity. Only the arenant is
    auto-built (owner decision 2026-12-24) so workers always have an arenant
    with --slice/--format jsonl, regardless of the engines being tested.
    """
    src_hash = current_source_hash()
    cache = BUNDLES_DIR / src_hash / "linux"
    arenant = cache / "intsect-arenant"
    if skip_build:
        if not arenant.exists():
            raise SystemExit(f"Error: --skip-build but no cached arenant at {arenant}")
        return arenant, src_hash

    log("Syncing source into WSL and building the worker arenant (O4)...")
    # tar the source on Windows, extract inside the WSL filesystem (building
    # in /mnt/c is much slower; D4).
    tar = subprocess.Popen(
        [
            "tar",
            "-czf",
            "-",
            "--exclude=intsect-cpp/build",
            "-C",
            str(REPO_ROOT),
            "intsect-cpp",
        ],
        stdout=subprocess.PIPE,
    )
    assert tar.stdout is not None
    r = wsl_run(
        f'mkdir -p "{WSL_SRC_DIR}" && tar -xzf - -C "{WSL_SRC_DIR}"',
        wsl_dist,
        stdin=tar.stdout,
        timeout=600,
    )
    tar.stdout.close()
    tar.wait()
    if r.returncode != 0:
        raise RuntimeError(f"source sync into WSL failed: {r.stderr.strip()}")

    r = wsl_run(
        f'cd "{WSL_SRC_DIR}/intsect-cpp" && cmake --preset release '
        f"&& cmake --build --preset release --target intsect-arenant",
        wsl_dist,
        timeout=3600,
    )
    if r.returncode != 0:
        raise RuntimeError(f"WSL release build failed:\n{r.stdout}\n{r.stderr}")

    build_dir = f"{WSL_SRC_DIR}/intsect-cpp/build/release"
    wsl_copy_out(f"{build_dir}/intsect-arenant/intsect-arenant", arenant, wsl_dist)
    log(f"Arenant cached at {cache.relative_to(REPO_ROOT)} (source {src_hash})")
    return arenant, src_hash


# ---------------------------------------------------------------------------
# Worker discovery (D1/D2)
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class Worker:
    host: str
    home: str
    dir_override: str = ""  # absolute deploy dir, set before deploy
    slice_index: int = 0
    slice_count: int = 1
    perft_mnps: float | None = None
    received_games: int = 0
    expected_games: int = 0
    exit_code: int | None = None

    @property
    def dir(self) -> str:
        return self.dir_override or f"{self.home}/arena"

    @property
    def complete(self) -> bool:
        return (
            self.exit_code == 0
            and self.expected_games > 0
            and self.received_games >= self.expected_games
        )


def read_hosts(path: Path) -> list:
    hosts = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if line:
            hosts.append(line)
    return hosts


def discover_workers(hosts: list) -> list:
    """Reachability check + OS detection per host (plan section 4, steps 1-2)."""
    workers = []
    for host in hosts:
        r = ssh_run(host, "true", timeout=15)
        if r.returncode != 0:
            warn(f"skipping unreachable host {host}")
            continue
        r = ssh_run(host, "uname -s; echo $HOME", timeout=15)
        if r.returncode != 0:
            warn(f"skipping host {host}: could not detect OS")
            continue
        lines = r.stdout.splitlines()
        os_name = lines[0].strip() if lines else ""
        home = lines[1].strip() if len(lines) > 1 else ""
        if os_name != "Linux":
            warn(
                f"skipping host {host}: stage 1 requires Linux workers, got {os_name!r}"
            )
            continue
        if not home:
            warn(f"skipping host {host}: could not determine home directory")
            continue
        workers.append(Worker(host=host, home=home))
        log(f"Worker {host}: Linux, home {home}")
    return workers


# ---------------------------------------------------------------------------
# Deploy (plan section 4, steps 3-4)
# ---------------------------------------------------------------------------


def deploy(staging: Path, worker: Worker) -> None:
    engines_dir = f"{worker.dir}/engines"
    r = ssh_run(worker.host, f"mkdir -p {shlex.quote(engines_dir)}", timeout=30)
    if r.returncode != 0:
        raise RuntimeError(f"mkdir on {worker.host} failed: {r.stderr.strip()}")
    r = run(
        [
            "scp",
            *SSH_OPTS,
            "-r",
            str(staging) + "/.",
            f"{worker.host}:{shlex.quote(worker.dir + '/')}",
        ],
        timeout=300,
    )
    if r.returncode != 0:
        raise RuntimeError(f"scp to {worker.host} failed: {r.stderr.strip()}")
    # scp from Windows does not preserve the execute bit (Windows has none to
    # send), so the deployed binaries would not be runnable. Set it explicitly.
    r = ssh_run(
        worker.host,
        f"chmod +x {shlex.quote(worker.dir + '/intsect-arenant')} "
        f"{shlex.quote(engines_dir)}/*",
        timeout=30,
    )
    if r.returncode != 0:
        raise RuntimeError(f"chmod on {worker.host} failed: {r.stderr.strip()}")


# ---------------------------------------------------------------------------
# Per-worker perft benchmark (D8)
# ---------------------------------------------------------------------------


class LineReader:
    """Blocking readline with a timeout, via a daemon thread and a queue."""

    def __init__(self, stream):
        self._queue: queue.Queue = queue.Queue()
        self._thread = threading.Thread(target=self._pump, args=(stream,), daemon=True)
        self._thread.start()

    def _pump(self, stream) -> None:
        try:
            for line in stream:
                self._queue.put(line)
        finally:
            self._queue.put(None)

    def read_line(self, timeout: float):
        try:
            return self._queue.get(timeout=timeout)
        except queue.Empty:
            return None


def read_until_ok(reader: LineReader, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = reader.read_line(max(0.1, deadline - time.monotonic()))
        if line is None:
            return False
        if line.strip() == "ok":
            return True
    return False


def perft_benchmark(
    worker: Worker, engine_name: str, depth: int, timeout: float = 120.0
):
    """Time perft(depth) on the worker; returns MN/s or None on failure.

    Release builds compile the perft logging out, so the node count is the
    fixed constant PERFT_NODES and the wall time between sending the command
    and receiving its 'ok' is the measurement.
    """
    nodes = PERFT_NODES.get(depth)
    if nodes is None:
        warn(f"no reference node count for perft depth {depth}; skipping benchmark")
        return None
    try:
        proc = subprocess.Popen(
            [
                *ssh_base(worker.host),
                f"cd {shlex.quote(worker.dir)} && "
                f"{shlex.quote('./engines/' + engine_name)}",
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        assert proc.stdin is not None and proc.stdout is not None
        reader = LineReader(proc.stdout)
        if not read_until_ok(reader, 30):  # greeting
            raise RuntimeError("no greeting")
        proc.stdin.write("newgame\n")
        proc.stdin.flush()
        if not read_until_ok(reader, 30):
            raise RuntimeError("newgame failed")
        start = time.perf_counter()
        proc.stdin.write(f"perft {depth}\n")
        proc.stdin.flush()
        if not read_until_ok(reader, timeout):
            raise RuntimeError("perft timed out")
        seconds = time.perf_counter() - start
        proc.stdin.write("quit\n")
        proc.stdin.flush()
        proc.wait(timeout=10)
        return nodes / seconds / 1e6
    except Exception as e:  # benchmark is context, never fatal (D8)
        warn(f"perft benchmark on {worker.host} failed: {e}")
        return None


# ---------------------------------------------------------------------------
# Aggregation
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class PairingStats:
    engine1: str
    engine2: str
    wins1: int = 0
    wins2: int = 0
    draws: int = 0
    errors: int = 0
    error_log: list = dataclasses.field(default_factory=list)
    positions: set = dataclasses.field(default_factory=set)

    @property
    def games(self) -> int:
        return self.wins1 + self.wins2 + self.draws

    def add(self, rec: dict) -> None:
        self.positions.add(rec["position_index"])
        if not rec["ok"]:
            self.errors += 1
            self.error_log.append(
                f"Position {rec['position_index'] + 1}, rep {rec['rep'] + 1}: {rec['error']}"
            )
            return
        victor = rec["victor"]
        if victor == "draw":
            self.draws += 1
        elif (victor == "white") == rec["engine1_is_white"]:
            self.wins1 += 1
        else:
            self.wins2 += 1


def los_percent(wins: int, losses: int) -> float:
    """Likelihood of superiority (normal approximation), draws excluded.

    LOS = Phi((W - L) / sqrt(W + L)). SPRT bounds are deferred (O6).
    """
    if wins + losses == 0:
        return 50.0
    z = (wins - losses) / math.sqrt(wins + losses)
    return 50.0 * (1.0 + math.erf(z / math.sqrt(2.0)))


def percent(part, total) -> str:
    return f"{part * 100.0 / total:.1f}" if total else "0.0"


# ---------------------------------------------------------------------------
# Report (O5): RESULTS-block style, like the arenant's text output
# ---------------------------------------------------------------------------


def format_pairing_block(
    stats: PairingStats, expected_games: int, total_positions: int
) -> str:
    bar = "=" * 70
    out = [f"\n{bar}", f"RESULTS {stats.engine1} vs {stats.engine2}", bar]
    out.append(f"Games played: {stats.games + stats.errors}/{expected_games}")
    out.append(f"Positions played: {len(stats.positions)}/{total_positions}")
    out.append(f"Errors encountered: {stats.errors}")
    out.append("")
    if stats.games > 0:
        total = stats.games
        out.append(f"{stats.engine1}:")
        out.append(f"  Wins: {stats.wins1} / {total} ({percent(stats.wins1, total)}%)")
        out.append("")
        out.append(f"{stats.engine2}:")
        out.append(f"  Wins: {stats.wins2} / {total} ({percent(stats.wins2, total)}%)")
        out.append("")
        out.append(f"Draws: {stats.draws} / {total} ({percent(stats.draws, total)}%)")
        out.append(
            f"LOS ({stats.engine1} stronger): "
            f"{los_percent(stats.wins1, stats.wins2):.1f}%"
        )
    else:
        out.append("No games completed successfully")
    if stats.error_log:
        out.append("")
        out.append("ERRORS LOG")
        out.extend(stats.error_log)
    out.append(bar)
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------
# Main run
# ---------------------------------------------------------------------------


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Distributed arena master: run the intsect arenant across "
        "Linux workers over SSH (DISTRIBUTED_ARENA_PLAN.md stage 1)."
    )
    ap.add_argument(
        "--hosts", default="hosts.txt", help="worker list (default: hosts.txt)"
    )
    ap.add_argument(
        "--engines-file",
        default="engines/cluster-engines.yaml",
        help="master-side engines file (default: engines/cluster-engines.yaml)",
    )
    ap.add_argument("--positions-file", default="starting_positions.txt")
    ap.add_argument(
        "--results-path",
        default="cluster_results.txt",
        help="merged report path (default: cluster_results.txt)",
    )
    ap.add_argument(
        "--time-limit", type=float, default=0.05, help="seconds per move (D8)"
    )
    ap.add_argument(
        "--jobs",
        type=int,
        default=1,
        help="parallel games per worker (default: 1; keep jobs x engine "
        "threads <= physical cores per machine)",
    )
    ap.add_argument("--max-positions", type=int, default=300)
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument(
        "--worker-dir",
        default="~/arena",
        help="remote deploy directory, ~ expands per worker (default: ~/arena)",
    )
    ap.add_argument(
        "--perft-depth",
        type=int,
        default=PERFT_DEPTH_DEFAULT,
        help=f"fixed-work benchmark depth (default: {PERFT_DEPTH_DEFAULT})",
    )
    ap.add_argument(
        "--no-perft", action="store_true", help="skip the per-worker perft benchmark"
    )
    ap.add_argument(
        "--skip-build",
        action="store_true",
        help="reuse the cached worker arenant without building (error if missing)",
    )
    ap.add_argument(
        "--wsl-dist", default="ubuntu", help="WSL distro name (default: ubuntu)"
    )
    args = ap.parse_args()

    hosts_path = Path(args.hosts)
    engines_path = Path(args.engines_file)
    positions_path = Path(args.positions_file)
    results_path = Path(args.results_path)
    perft_cache_path = REPO_ROOT / "perft_cache.json"
    for p, what in [
        (hosts_path, "hosts file"),
        (engines_path, "engines file"),
        (positions_path, "positions file"),
    ]:
        if not p.exists():
            raise SystemExit(f"Error: {what} not found: {p}")

    # --- Discover workers (D1/D2) -------------------------------------------
    hosts = read_hosts(hosts_path)
    if not hosts:
        raise SystemExit(f"Error: no hosts in {hosts_path}")
    log(f"Checking {len(hosts)} host(s) from {hosts_path}...")
    workers = discover_workers(hosts)
    if not workers:
        raise SystemExit("Error: no reachable Linux workers; nothing to run on")
    n_workers = len(workers)
    for i, w in enumerate(workers):
        w.slice_index, w.slice_count = i, n_workers
        if args.worker_dir.startswith("~"):
            w.dir_override = args.worker_dir.replace("~", w.home, 1)
        else:
            w.dir_override = args.worker_dir
    log(
        f"{n_workers} worker(s) available; slices 0/{n_workers}.."
        f"{n_workers - 1}/{n_workers}"
    )

    # --- Resolve engines and build the worker arenant (O4) -------------------
    intsect_installs, existing_installs = resolve_engines(engines_path)
    installs = intsect_installs + existing_installs
    if not installs:
        raise SystemExit("Error: engines file has no usable entries")
    if not args.skip_build:
        check_wsl(args.wsl_dist)

    # The worker arenant is auto-built from the working tree so workers always
    # are up to date (owner decision 2026-12-24); the engines
    # themselves come from the engines file as plain paths.
    arenant, src_hash = build_arenant(args.wsl_dist, args.skip_build)

    intsect_names = [i.name for i in intsect_installs]
    existing_names = [i.name for i in existing_installs]
    faceoffs = plan_faceoffs(intsect_names, existing_names)
    if not faceoffs:
        raise SystemExit("Error: engines file produces no faceoffs")

    # --- Expected games ------------------------------------------------------
    positions = [
        l.strip()
        for l in positions_path.read_text(encoding="utf-8").splitlines()
        if l.strip()
    ]
    n_positions = min(args.max_positions, len(positions))
    reps = max(0, args.reps)
    games_per_position = reps * 2 * len(faceoffs)
    expected_total = n_positions * games_per_position
    for w in workers:
        in_slice = sum(
            1 for idx in range(n_positions) if idx % n_workers == w.slice_index
        )
        w.expected_games = in_slice * games_per_position
    log(
        f"Positions: {n_positions}, faceoffs: {len(faceoffs)}, "
        f"expected games total: {expected_total}"
    )

    # --- Aggregation state (fresh every run; no cross-run state is kept) ------
    stats: dict = {f: PairingStats(engine1=f[0], engine2=f[1]) for f in faceoffs}

    # --- Stage and deploy -----------------------------------------------------
    log("Staging bundle...")
    with tempfile.TemporaryDirectory(prefix="arena-bundle-") as staging_common_dir:
        staging_common = Path(staging_common_dir)
        (staging_common / "engines").mkdir()
        shutil.copy(arenant, staging_common / "intsect-arenant")
        for inst in installs:
            shutil.copy(inst.local_binary, staging_common / "engines" / inst.name)
        shutil.copy(positions_path, staging_common / "starting_positions.txt")

        for w in workers:
            log(f"Deploying to {w.host}:{w.dir}...")
            with tempfile.TemporaryDirectory(prefix="arena-deploy-") as staging_dir:
                staging = Path(staging_dir)
                # Local execute bits are meaningless on the Windows master (and scp
                # would not preserve them anyway); deploy() chmods on the worker.
                shutil.copytree(staging_common, staging, dirs_exist_ok=True)
                # Per-worker engines.yaml with absolute paths (the arenant does not
                # expand ~ itself), so each worker's home directory is honored.
                lines = ["intsect:"]
                for inst in intsect_installs:
                    lines.append(f"  - {w.dir}/engines/{inst.name}")
                lines.append("existing_engines:")
                for inst in existing_installs:
                    lines.append(f"  - {w.dir}/engines/{inst.name}")
                (staging / "engines.yaml").write_text(
                    "\n".join(lines) + "\n", encoding="utf-8"
                )
                deploy(staging, w)

    # --- Perft benchmark (D8), cached per host+engine binary ------------------
    perft_cache = {}
    if perft_cache_path.exists():
        try:
            perft_cache = json.loads(perft_cache_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            perft_cache = {}
    if not args.no_perft:
        # Fixed work, so MN/s compares machines (D8). Benchmark with the first
        # intsect engine (else the first engine listed).
        bench = intsect_installs[0] if intsect_installs else installs[0]
        bench_hash = hashlib.sha256(bench.local_binary.read_bytes()).hexdigest()[:16]
        for w in workers:
            key = f"{w.host}|{bench.name}|{bench_hash}"
            if key in perft_cache:
                w.perft_mnps = perft_cache[key]["mnps"]
                continue
            mnps = perft_benchmark(w, bench.name, args.perft_depth)
            if mnps is not None:
                w.perft_mnps = mnps
                perft_cache[key] = {
                    "mnps": mnps,
                    "depth": args.perft_depth,
                    "ts": datetime.datetime.now().isoformat(timespec="seconds"),
                }
                log(
                    f"Perft benchmark {w.host}: {mnps:.1f} MN/s "
                    f"(perft {args.perft_depth}, fixed work)"
                )

    # --- Launch workers and aggregate live (plan section 4, steps 5-6) -------
    results_path.parent.mkdir(parents=True, exist_ok=True)
    results_path.write_text("", encoding="utf-8")  # the arenant truncates too

    record_queue: queue.Queue = queue.Queue()
    logs_dir = REPO_ROOT / "logs"
    logs_dir.mkdir(exist_ok=True)

    def worker_thread(w: Worker) -> None:
        cmd = (
            f"cd {shlex.quote(w.dir)} && ./intsect-arenant "
            "--engines-file engines.yaml "
            f"--positions-file starting_positions.txt "
            f"--slice {w.slice_index}/{w.slice_count} --format jsonl "
            f"--jobs {args.jobs} --time-limit {args.time_limit} "
            f"--max-positions {args.max_positions} --reps {args.reps}"
        )
        log(f"Launching {w.host} (slice {w.slice_index}/{w.slice_count})")
        proc = subprocess.Popen(
            [*ssh_base(w.host), cmd],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        assert proc.stdout is not None and proc.stderr is not None
        err_log = open(
            logs_dir / f"{sanitize(w.host)}.stderr.log", "w", encoding="utf-8"
        )

        def drain_stderr() -> None:
            for line in proc.stderr:
                err_log.write(line)
            err_log.close()

        threading.Thread(target=drain_stderr, daemon=True).start()
        for line in proc.stdout:
            line = line.strip()
            if not line:
                continue
            try:
                rec = json.loads(line)
            except json.JSONDecodeError:
                warn(f"{w.host}: skipping non-JSON stdout line: {line[:120]!r}")
                continue
            record_queue.put((w, rec))
        proc.wait()
        w.exit_code = proc.returncode
        record_queue.put((w, None))  # sentinel: worker done

    threads = [
        threading.Thread(target=worker_thread, args=(w,), daemon=True) for w in workers
    ]
    for t in threads:
        t.start()

    checkpoint_every = max(1, args.jobs) * 5  # O1
    received = 0
    done_workers = 0
    log(f"Aggregating live; checkpoint every {checkpoint_every} game lines (O1)...")
    while done_workers < n_workers:
        try:
            w, rec = record_queue.get(timeout=0.5)
        except queue.Empty:
            continue
        if rec is None:
            done_workers += 1
            status = "finished" if w.exit_code == 0 else f"exit code {w.exit_code}"
            log(
                f"Worker {w.host} {status}: {w.received_games}/{w.expected_games} games"
            )
            continue
        w.received_games += 1
        received += 1
        key = (rec["engine1"], rec["engine2"])
        if key in stats:
            stats[key].add(rec)
        if received % checkpoint_every == 0:
            log(f"--- checkpoint: {received} game lines received ---")
            for f in faceoffs:
                s = stats[f]
                if s.games or s.errors:
                    score = (
                        percent(s.wins1 + s.draws / 2, s.games) if s.games else "0.0"
                    )
                    log(
                        f"    {s.engine1} vs {s.engine2}: {s.wins1}-{s.wins2}-{s.draws} "
                        f"(score {score}%, LOS {los_percent(s.wins1, s.wins2):.1f}%, "
                        f"errors {s.errors})"
                    )
    for t in threads:
        t.join(timeout=10)

    # --- Final report (O5/O6) -------------------------------------------------
    now = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    report = []
    bar = "=" * 70
    report.append(f"\n{bar}")
    report.append("DISTRIBUTED ARENA — MERGED REPORT")
    report.append(bar)
    report.append(f"Date: {now}")
    report.append(
        f"Time limit: {args.time_limit} s/move, jobs per worker: {args.jobs}, "
        f"reps: {args.reps}, max positions: {args.max_positions}"
    )
    report.append(
        f"Engines file: {engines_path}, positions: {positions_path} "
        f"({n_positions} positions)"
    )
    report.append(
        f"Worker arenant: bundles/{src_hash}/linux (auto-built from the working tree)"
    )
    report.append("")
    report.append("Workers:")
    for w in workers:
        perft = f"{w.perft_mnps:.1f} MN/s" if w.perft_mnps else "n/a"
        status = "complete" if w.complete else "INCOMPLETE"
        report.append(
            f"  {w.host}: slice {w.slice_index}/{w.slice_count}, "
            f"games {w.received_games}/{w.expected_games}, {status}, "
            f"perft {perft}, exit {w.exit_code}"
        )
    report.append("")
    incomplete = [w for w in workers if not w.complete]
    if incomplete:
        report.append(
            "INCOMPLETE SLICES (D10): "
            + ", ".join(w.host for w in incomplete)
            + " — re-running recomputes the full match."
        )
        report.append("")
    recorded = sum(s.games + s.errors for s in stats.values())
    missing = expected_total - recorded
    if missing > 0:
        report.append(
            f"Missing games vs the full position set: {missing} "
            f"(expected {expected_total}, recorded {recorded})"
        )
        report.append("")
    for f in faceoffs:
        report.append(
            format_pairing_block(stats[f], n_positions * reps * 2, n_positions)
        )
    report_text = "\n".join(report)
    log(report_text)
    with open(results_path, "a", encoding="utf-8") as f:
        f.write(report_text)
    log(f"\nReport written to {results_path}")

    perft_cache_path.write_text(json.dumps(perft_cache, indent=2), encoding="utf-8")

    if incomplete or missing > 0:
        warn("run finished with incomplete slices or missing games; see report")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
