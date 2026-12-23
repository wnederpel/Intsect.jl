# Linux worker setup (distributed arena, stage 1)

One-time setup of a clean Ubuntu machine as an arena worker. After this, the
master (`arena-master.py`) needs zero manual work per run: it discovers the
worker via `hosts.txt`, deploys the bundle over `scp`, and launches the arenant
over `ssh`. See `DISTRIBUTED_ARENA_PLAN.md` for the design (D1/D2/D11).

## 1. Install Ubuntu

A clean install is preferred (less background jitter than an aged install, and
comparable across machines). Nothing else is needed on the machine — no engine
binaries, no build tools; the master pushes everything.

## 2. Install and start sshd (the only service)

```bash
sudo apt update
sudo apt install -y openssh-server
sudo systemctl enable --now ssh
```

Keep the machine patched (`sudo apt upgrade` regularly) — it is a generic home
machine on the LAN (D11).

## 3. Allow the master's SSH key

On the **master** (Windows dev machine), create a key if you don't have one:

```bash
ssh-keygen -t ed25519
```

Copy the public key to the worker (run from the master, replaces password auth
for this one time):

```bash
ssh-copy-id user@worker-ip
# or manually: append the contents of ~/.ssh/id_ed25519.pub on the master
# to ~/.ssh/authorized_keys on the worker (chmod 700 ~/.ssh, 600 authorized_keys)
```

Verify passwordless login from the master:

```bash
ssh -o BatchMode=yes user@worker-ip true && echo OK
```

`BatchMode=yes` is what the master uses everywhere: key auth only, never a
password prompt.

## 4. (Optional) install external engines

Only needed if `engines/cluster-engines.yaml` references external engines by
absolute worker-side path (e.g. `/opt/engines/MzingaEngine`). Install them at
exactly those paths on every worker. Intsect engines are **not** installed
manually — the master builds and deploys them (`current` / `ref:<git-ref>`).

## 5. Add the worker to the master's hosts.txt

On the master, repo root `hosts.txt`, one per line:

```
user@worker-ip
```

## 6. Firewall / network

Home LAN only (D11): the worker's sshd should not be reachable from the
internet. No other ports or services are needed — the arenant and engines are
launched per run over the SSH channel and exit when the run ends.

## What a run looks like on the worker

The master `scp`s a bundle into `~/arena/` (override with `--worker-dir`):

```
~/arena/
  intsect-arenant          # from the working-tree build (has --slice/--format)
  engines/
    intsect-cli-current   # working-tree engine (release build)
    intsect-cli-<ref>     # engines built from git refs, if configured
  engines.yaml             # generated, absolute worker-side paths
  starting_positions.txt
```

then runs, per worker *i* of *n*:

```bash
cd ~/arena && ./intsect-arenant --engines-file engines.yaml \
  --positions-file starting_positions.txt --slice i/n --format jsonl \
  --jobs <n> --time-limit <t>
```

stdout streams one JSON line per completed game back to the master; human-readable
output goes to stderr (captured by the master into `logs/<host>.stderr.log`).
Nothing persists on the worker between runs except the deployed bundle.
