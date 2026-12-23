#!/usr/bin/env python3
"""arena-master.py — distributed arena master (DISTRIBUTED_ARENA_PLAN.md, stage 1).

Runs the intsect arenant across a home cluster of Linux workers over SSH:
discovers reachable workers from hosts.txt, builds and deploys a Linux bundle
via WSL, launches one sliced arenant per worker (--slice i/n --format jsonl),
aggregates the streamed per-game JSONL lines live, and writes a merged report
in the arenant's RESULTS-block style.

Design decisions implemented here (see
intsect-cpp/intsect-docs/DISTRIBUTED_ARENA_PLAN.md):

  D1/D2  SSH is the entire worker infrastructure; discovery is a static
         hosts.txt plus a reachability check. No daemons, no extra ports.
  D3/D4  The master is the Windows dev machine; the Linux bundle is built in
         one persistent WSL directory (incremental; Ninja no-ops when nothing
         changed) and cached under bundles/<source-hash>/linux/.
  D5/D6  Workers stream one JSON line per completed game on stdout; positions
         are sliced strided (index % n == i) via the arenant's --slice.
  D7     Every worker plays every engine pairing; only positions are sliced,
         so hardware speed differences bias all pairings equally.
  D8     Fixed time limit per run, release builds only; a per-worker perft
         benchmark (fixed work) is recorded once per machine for context.
  D9     Old engine versions are git refs (the repo has no tags), materialized
         on demand and cached under bundles/<commit>/linux/.
  D10    Unreachable at start -> skip with a warning; dies mid-run -> reported
         as an incomplete slice; re-running fills gaps; games are deduplicated
         by identity (pairing, position index, rep, color assignment).
  D11    Home LAN only, SSH key auth (BatchMode), nothing exposed.
  O1     Console checkpoint every jobs*5 received game lines.
  O4     The incremental WSL build always runs for the working tree; the
         bundle is copied into bundles/<source-hash>/linux/ for identity.
  O5     Persistence mirrors the arenant: a results .txt (RESULTS-block style)
         plus console logging as results arrive. A sidecar .games.jsonl log
         persists game identities across runs for dedup.
  O6     Score %, draws, errors and LOS are reported; SPRT bounds deferred.

Master-side engines file (same YAML subset as the arenant's engines file):

  intsect:
    - current              # working tree, incremental WSL build
    - ref:my-branch        # any git ref (commit, branch); built and cached
  existing_engines:
    - /opt/engines/MzingaEngine   # absolute path already present on workers

Only Python's standard library is used. Requires the Windows OpenSSH client
(ssh/scp on PATH) and WSL with clang++, ninja and cmake for bundle builds.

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
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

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
WSL_REFS_DIR = "$HOME/arena-refs"  # per-ref source materialization (D9)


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


def parse_engines_yaml(text: str) -> dict:
    out: dict[str, list[str]] = {}
    current_key = ""
    for raw_line in text.splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("-"):
            if current_key:
                out.setdefault(current_key, []).append(line[1:].strip().strip("'\""))
            continue
        if ":" not in line:
            continue
        key, _, rest = line.partition(":")
        current_key = key.strip()
        rest = rest.strip()
        if not rest:
            out.setdefault(current_key, [])
        elif rest == "[]":
            out[current_key] = []
        elif rest.startswith("[") and rest.endswith("]"):
            out[current_key] = [
                i.strip().strip("'\"") for i in rest[1:-1].split(",") if i.strip()
            ]
        else:
            out[current_key] = [rest.strip("'\"")]
    return out


# ---------------------------------------------------------------------------
# Engine installs: what runs on the workers
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class EngineInstall:
    name: str  # engine name on the worker (binary file name)
    kind: str  # "current" | "ref" | "external"
    ref: str | None = None  # git ref for kind == "ref"
    external_path: str | None = None  # worker-side absolute path for "external"
    local_binary: Path | None = None  # built binary in the bundle cache


def resolve_engines(engines_file: Path) -> tuple[list, list]:
    """Parse the master-side engines file into intsect and existing installs."""
    data = parse_engines_yaml(engines_file.read_text(encoding="utf-8"))
    intsect_entries = data.get("intsect", [])
    existing_entries = data.get("existing_engines", [])

    def resolve(entry: str, is_intsect: bool) -> EngineInstall:
        entry = entry.strip()
        if is_intsect and entry == "current":
            return EngineInstall(name="intsect-cli-current", kind="current")
        if is_intsect and entry.startswith("ref:"):
            ref = entry[len("ref:") :].strip()
            if not ref:
                raise SystemExit(
                    f"Error: empty git ref in engines file entry: {entry!r}"
                )
            return EngineInstall(
                name=f"intsect-cli-{sanitize(ref)}", kind="ref", ref=ref
            )
        if entry.startswith("/"):
            # External engine already installed on the workers (D9: old intsect
            # versions are refs, not binaries; other engines are worker-side).
            return EngineInstall(
                name=Path(entry).name, kind="external", external_path=entry
            )
        raise SystemExit(
            f"Error: cannot use engines file entry {entry!r} on Linux workers.\n"
            "Use 'current', 'ref:<git-ref>' for intsect engines, or an absolute\n"
            "worker-side path (starting with /) for external engines."
        )

    intsect = [resolve(e, True) for e in intsect_entries]
    existing = [resolve(e, False) for e in existing_entries]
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
# Bundle building via WSL (D4/O4 for the working tree, D9 for git refs)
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


def build_current_bundle(wsl_dist: str | None, skip_build: bool) -> tuple:
    """Build the working tree in the persistent WSL dir (O4).

    Returns (arenant binary, intsect-cli binary, source hash). The incremental
    build no-ops in about a second when nothing changed; the artifacts are
    copied into bundles/<source-hash>/linux/ for version identity.
    """
    src_hash = current_source_hash()
    cache = BUNDLES_DIR / src_hash / "linux"
    arenant = cache / "intsect-arenant"
    cli = cache / "intsect-cli"
    if skip_build:
        if not (arenant.exists() and cli.exists()):
            raise SystemExit(f"Error: --skip-build but no cached bundle at {cache}")
        return arenant, cli, src_hash

    log("Syncing source into WSL and running the incremental release build (O4)...")
    # tar the needed paths on Windows, extract inside the WSL filesystem
    # (building in /mnt/c is much slower; D4).
    tar = subprocess.Popen(
        [
            "tar",
            "-czf",
            "-",
            "--exclude=intsect-cpp/build",
            "-C",
            str(REPO_ROOT),
            "intsect-cpp",
            "starting_positions.txt",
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
        f"&& cmake --build --preset release --target intsect-cli intsect-arenant",
        wsl_dist,
        timeout=3600,
    )
    if r.returncode != 0:
        raise RuntimeError(f"WSL release build failed:\n{r.stdout}\n{r.stderr}")

    build_dir = f"{WSL_SRC_DIR}/intsect-cpp/build/release"
    wsl_copy_out(f"{build_dir}/intsect-arenant/intsect-arenant", arenant, wsl_dist)
    wsl_copy_out(f"{build_dir}/intsect-cli/intsect-cli", cli, wsl_dist)
    log(f"Bundle cached at {cache.relative_to(REPO_ROOT)} (source {src_hash})")
    return arenant, cli, src_hash


def build_ref_engine(ref: str, wsl_dist: str | None, skip_build: bool) -> tuple:
    """Materialize and build intsect-cli from a git ref (D9), cached by commit.

    Returns (cli binary, commit sha). Only the engine is built from the ref;
    the arenant always comes from the working tree so that workers have the
    --slice/--format options regardless of how old the engine is.
    """
    sha = git("rev-parse", ref)
    key = sha[:16]
    cache = BUNDLES_DIR / key / "linux"
    cli = cache / "intsect-cli"
    if cli.exists():
        return cli, sha
    if skip_build:
        raise SystemExit(
            f"Error: --skip-build but no cached bundle for ref {ref!r} ({key})"
        )

    log(
        f"Building engine from git ref {ref!r} ({key}) — first time only, then cached (D9)..."
    )
    archive = subprocess.Popen(
        ["git", "archive", "--format=tar", ref, "intsect-cpp"],
        cwd=REPO_ROOT,
        stdout=subprocess.PIPE,
    )
    assert archive.stdout is not None
    r = wsl_run(
        f'mkdir -p "{WSL_REFS_DIR}/{key}" && tar -xf - -C "{WSL_REFS_DIR}/{key}"',
        wsl_dist,
        stdin=archive.stdout,
        timeout=600,
    )
    archive.stdout.close()
    archive.wait()
    if r.returncode != 0:
        raise RuntimeError(
            f"materializing ref {ref!r} in WSL failed: {r.stderr.strip()}"
        )

    r = wsl_run(
        f'cd "{WSL_REFS_DIR}/{key}/intsect-cpp" && cmake --preset release '
        f"&& cmake --build --preset release --target intsect-cli",
        wsl_dist,
        timeout=3600,
    )
    if r.returncode != 0:
        raise RuntimeError(f"WSL build of ref {ref!r} failed:\n{r.stdout}\n{r.stderr}")

    wsl_copy_out(
        f"{WSL_REFS_DIR}/{key}/intsect-cpp/build/release/intsect-cli/intsect-cli",
        cli,
        wsl_dist,
    )
    log(f"Engine cached at {cache.relative_to(REPO_ROOT)}")
    return cli, sha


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
    r = ssh_run(worker.host, f"mkdir -p {worker.dir}/engines", timeout=30)
    if r.returncode != 0:
        raise RuntimeError(f"mkdir on {worker.host} failed: {r.stderr.strip()}")
    r = run(
        ["scp", *SSH_OPTS, "-r", str(staging) + "/.", f"{worker.host}:{worker.dir}/"],
        timeout=300,
    )
    if r.returncode != 0:
        raise RuntimeError(f"scp to {worker.host} failed: {r.stderr.strip()}")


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
            [*ssh_base(worker.host), f"cd {worker.dir} && ./engines/{engine_name}"],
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


def game_identity(rec: dict) -> tuple:
    """Dedup key (D10): pairing, position index, rep, color assignment.

    JSONL line order is completion order — nondeterministic under --jobs > 1
    and across workers — so consumers must key on identity, never line order.
    """
    return (
        rec["engine1"],
        rec["engine2"],
        rec["position_index"],
        rec["rep"],
        rec["engine1_is_white"],
    )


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
        help="merged report path; a sidecar .games.jsonl persists game "
        "identities across runs for dedup (default: cluster_results.txt)",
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
        help="reuse cached bundles without building (error if missing)",
    )
    ap.add_argument(
        "--wsl-dist", default=None, help="WSL distro name (default: default)"
    )
    args = ap.parse_args()

    hosts_path = Path(args.hosts)
    engines_path = Path(args.engines_file)
    positions_path = Path(args.positions_file)
    results_path = Path(args.results_path)
    games_log_path = results_path.with_suffix(results_path.suffix + ".games.jsonl")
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

    # --- Resolve engines and build bundles (D4/D9/O4) ------------------------
    intsect_installs, existing_installs = resolve_engines(engines_path)
    installs = intsect_installs + existing_installs
    if not installs:
        raise SystemExit("Error: engines file has no usable entries")
    if any(i.kind in ("current", "ref") for i in installs) and not args.skip_build:
        check_wsl(args.wsl_dist)

    # The arenant always comes from the working-tree build so workers have
    # --slice/--format jsonl regardless of engine versions (D9).
    arenant, cli_current, src_hash = build_current_bundle(
        args.wsl_dist, args.skip_build
    )
    for inst in installs:
        if inst.kind == "current":
            inst.local_binary = cli_current
        elif inst.kind == "ref":
            inst.local_binary, _ = build_ref_engine(
                inst.ref, args.wsl_dist, args.skip_build
            )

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

    # --- Dedup state from previous runs (D10/O5) -----------------------------
    seen: set = set()
    stats: dict = {f: PairingStats(engine1=f[0], engine2=f[1]) for f in faceoffs}
    if games_log_path.exists():
        loaded = 0
        for line in games_log_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                rec = json.loads(line)
            except json.JSONDecodeError:
                continue
            ident = game_identity(rec)
            if ident in seen:
                continue
            seen.add(ident)
            key = (rec["engine1"], rec["engine2"])
            if key in stats:
                stats[key].add(rec)
                loaded += 1
        if loaded:
            log(
                f"Loaded {loaded} previously recorded game(s) from {games_log_path.name} "
                f"(dedup, D10)"
            )

    # --- Stage and deploy -----------------------------------------------------
    log("Staging bundle...")
    staging_common = Path(tempfile.mkdtemp(prefix="arena-bundle-"))
    (staging_common / "engines").mkdir()
    (staging_common / "intsect-arenant").write_bytes(arenant.read_bytes())
    (staging_common / "intsect-arenant").chmod(0o755)
    for inst in installs:
        if inst.kind == "external":
            continue
        assert inst.local_binary is not None
        target = staging_common / "engines" / inst.name
        target.write_bytes(inst.local_binary.read_bytes())
        target.chmod(0o755)
    (staging_common / "starting_positions.txt").write_bytes(positions_path.read_bytes())

    for w in workers:
        log(f"Deploying to {w.host}:{w.dir}...")
        staging = Path(tempfile.mkdtemp(prefix="arena-deploy-"))
        for item in staging_common.iterdir():
            dest = staging / item.name
            if item.is_dir():
                dest.mkdir()
                for f in item.iterdir():
                    (dest / f.name).write_bytes(f.read_bytes())
                    (dest / f.name).chmod(0o755)
            else:
                dest.write_bytes(item.read_bytes())
                dest.chmod(0o755)
        # Per-worker engines.yaml with absolute paths (the arenant does not
        # expand ~ itself), so each worker's home directory is honored.
        lines = ["intsect:"]
        for inst in intsect_installs:
            lines.append(f"  - {w.dir}/engines/{inst.name}")
        lines.append("existing_engines:")
        for inst in existing_installs:
            lines.append(f"  - {inst.external_path}")
        (staging / "engines.yaml").write_text("\n".join(lines) + "\n", encoding="utf-8")
        deploy(staging, w)

    # --- Perft benchmark (D8), cached per host+bundle ------------------------
    perft_cache = {}
    if perft_cache_path.exists():
        try:
            perft_cache = json.loads(perft_cache_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            perft_cache = {}
    if not args.no_perft:
        bench_engine = next((i.name for i in installs if i.kind == "current"), None)
        if bench_engine is None:
            bench_engine = next((i.name for i in installs if i.kind == "ref"), None)
        if bench_engine is None:
            warn("no built intsect engine to benchmark; skipping perft")
        else:
            for w in workers:
                key = f"{w.host}|{src_hash}"
                if key in perft_cache:
                    w.perft_mnps = perft_cache[key]["mnps"]
                    continue
                mnps = perft_benchmark(w, bench_engine, args.perft_depth)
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
    games_log = open(games_log_path, "a", encoding="utf-8")

    record_queue: queue.Queue = queue.Queue()
    logs_dir = REPO_ROOT / "logs"
    logs_dir.mkdir(exist_ok=True)

    def worker_thread(w: Worker) -> None:
        cmd = (
            f"cd {w.dir} && ./intsect-arenant --engines-file engines.yaml "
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
            record_queue.put((w, rec, line))
        proc.wait()
        w.exit_code = proc.returncode
        record_queue.put((w, None, None))  # sentinel: worker done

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
            w, rec, raw = record_queue.get(timeout=0.5)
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
        ident = game_identity(rec)
        if ident in seen:
            continue  # dedup (D10)
        seen.add(ident)
        games_log.write(raw + "\n")
        games_log.flush()
        key = (rec["engine1"], rec["engine2"])
        if key in stats:
            stats[key].add(rec)
        if received % checkpoint_every == 0:
            log(
                f"--- checkpoint: {received} game lines received, "
                f"{len(seen)} unique games ---"
            )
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
    games_log.close()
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
    report.append(f"Bundle: bundles/{src_hash}/linux (working tree)")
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
            + " — re-running fills the gaps; games are deduplicated by identity."
        )
        report.append("")
    missing = expected_total - len(seen)
    if missing > 0:
        report.append(
            f"Missing games vs the full position set: {missing} "
            f"(expected {expected_total}, recorded {len(seen)})"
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
    log(f"Game log (dedup across runs): {games_log_path}")

    perft_cache_path.write_text(json.dumps(perft_cache, indent=2), encoding="utf-8")

    if incomplete or missing > 0:
        warn("run finished with incomplete slices or missing games; see report")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
