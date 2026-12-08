#!/usr/bin/env python3
"""
StrategyPaste.py — copy this StrategyEngine2 folder to the remote dev server
over SFTP (paramiko), no local ssh/rsync/sshpass needed.

Local:  .../SampleCode-I20_Rocky9_test/src/StrategyEngine2/  (this folder)
Remote: 10.180.2.16 : /home/utrade_dev/Rudra_Algo/ApiStrategyUtrade/src/StrategyEngine/

Usage:
    python3 StrategyPaste.py                       # prompts for user + password
    python3 StrategyPaste.py --user utrade_dev      # prompts only for password
    python3 StrategyPaste.py --dry-run              # list what would be copied, upload nothing
    python3 StrategyPaste.py --include-test-engine  # also copy Test_Engine/bin, Test_Engine/out
    python3 StrategyPaste.py --pubkey               # use SSH key auth, no password prompt

Requires paramiko (pip install --user paramiko).

By default this EXCLUDES build/output noise that shouldn't be pushed as
"source": Test_Engine/bin/, Test_Engine/out/, __pycache__/, *.bak, *.pyc,
and param.py's scratch files (params.txt/params.out). Pass
--include-test-engine to also push Test_Engine/bin and Test_Engine/out.

Auth: the password is read via getpass (hidden input) at run time — never
accepted as a CLI argument, never read from an environment variable, never
written to disk. It lives only in this process's memory for the duration of
the SSH connection. Use --pubkey instead if the box has key-based auth set
up, to skip the password prompt entirely.
"""
import argparse
import fnmatch
import getpass
import os
import sys

try:
    import paramiko
except ImportError:
    print("[StrategyPaste] ERROR: paramiko is not installed.\n"
          "  Install it with: python3 -m pip install --user paramiko",
          file=sys.stderr)
    sys.exit(1)

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))   # .../src/StrategyEngine2 (local source)

DEFAULT_HOST       = "10.180.2.16"
DEFAULT_REMOTE_DIR = "/home/utrade_dev/Rudra_Algo/ApiStrategyUtrade/src/StrategyEngine"

# Relative-path glob patterns, matched against the POSIX-style path of each
# file/dir relative to SCRIPT_DIR (e.g. "Test_Engine/bin/foo", "__pycache__").
DEFAULT_EXCLUDES = [
    "__pycache__", "__pycache__/*",
    "*.pyc",
    "*.bak",
    # "params.txt",     # param.py's scratch copy — regenerated on demand, not source
    # "params.out",     # ditto
]
TEST_ENGINE_EXCLUDES = [
    "Test_Engine/bin", "Test_Engine/bin/*",
    "Test_Engine/out", "Test_Engine/out/*",
]


def die(msg: str):
    print(f"\n[StrategyPaste] ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def log(msg: str):
    print(f"[StrategyPaste] {msg}")


def is_excluded(relpath: str, patterns) -> bool:
    relpath = relpath.replace(os.sep, "/")
    for pat in patterns:
        if fnmatch.fnmatch(relpath, pat):
            return True
    return False


def collect_files(root: str, excludes):
    """Walk root, return sorted list of (local_abs_path, relpath) for every
    file NOT matching an exclude pattern, pruning excluded directories so
    we never even descend into e.g. Test_Engine/bin."""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        relroot = os.path.relpath(dirpath, root)
        relroot = "" if relroot == "." else relroot.replace(os.sep, "/")

        # Prune excluded directories in place so os.walk doesn't descend.
        kept = []
        for d in dirnames:
            rd = f"{relroot}/{d}" if relroot else d
            if is_excluded(rd, excludes) or is_excluded(rd + "/*", excludes):
                continue
            kept.append(d)
        dirnames[:] = kept

        for f in filenames:
            rf = f"{relroot}/{f}" if relroot else f
            if is_excluded(rf, excludes):
                continue
            out.append((os.path.join(dirpath, f), rf))
    out.sort(key=lambda t: t[1])
    return out


def sftp_makedirs(sftp: "paramiko.SFTPClient", remote_dir: str):
    """mkdir -p over SFTP — paramiko has no built-in recursive mkdir."""
    parts = remote_dir.strip("/").split("/")
    cur = ""
    for p in parts:
        cur += "/" + p
        try:
            sftp.stat(cur)
        except FileNotFoundError:
            sftp.mkdir(cur)


def main():
    ap = argparse.ArgumentParser(
        description="Copy this StrategyEngine2 folder's contents to the "
                     "remote StrategyEngine folder on the dev server, over "
                     "SFTP (paramiko).")
    ap.add_argument("--host", default=DEFAULT_HOST,
                     help=f"remote host (default: {DEFAULT_HOST})")
    ap.add_argument("--user", default=None,
                     help="remote SSH username (prompted if omitted)")
    ap.add_argument("--remote-dir", default=DEFAULT_REMOTE_DIR,
                     help=f"remote destination directory "
                          f"(default: {DEFAULT_REMOTE_DIR})")
    ap.add_argument("--port", type=int, default=22, help="SSH port (default: 22)")
    ap.add_argument("--dry-run", action="store_true",
                     help="list what would be copied; upload nothing")
    ap.add_argument("--include-test-engine", action="store_true",
                     help="also copy Test_Engine/bin and Test_Engine/out "
                          "(excluded by default — build output, not source)")
    ap.add_argument("--pubkey", action="store_true",
                     help="skip password prompt entirely — use SSH key auth "
                          "already set up for this host/user (paramiko's "
                          "default agent/known-key lookup)")
    args = ap.parse_args()

    excludes = list(DEFAULT_EXCLUDES)
    if not args.include_test_engine:
        excludes += TEST_ENGINE_EXCLUDES

    files = collect_files(SCRIPT_DIR, excludes)
    if not files:
        die("no files found to copy (check exclude patterns?)")

    total_bytes = sum(os.path.getsize(p) for p, _ in files)
    log(f"local source : {SCRIPT_DIR}/")
    log(f"remote target: {args.remote_dir}/  (on {args.host}:{args.port})")
    log(f"{len(files)} file(s), {total_bytes/1024/1024:.1f} MiB — "
        f"excluding: {', '.join(sorted(set(excludes)))}")

    if args.dry_run:
        log("DRY RUN — files that WOULD be copied:")
        for _, rel in files:
            print(f"  {rel}")
        log("DRY RUN complete — nothing was uploaded")
        return

    user = args.user or input(f"SSH username for {args.host}: ").strip()
    if not user:
        die("username cannot be empty")

    connect_kwargs = dict(hostname=args.host, port=args.port, username=user,
                           timeout=15)
    if not args.pubkey:
        password = getpass.getpass(f"SSH password for {user}@{args.host}: ")
        if not password:
            die("password cannot be empty (or pass --pubkey if using key auth)")
        connect_kwargs["password"] = password
        connect_kwargs["allow_agent"] = False
        connect_kwargs["look_for_keys"] = False

    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    try:
        log(f"connecting to {user}@{args.host}:{args.port} ...")
        client.connect(**connect_kwargs)
    except paramiko.AuthenticationException:
        die("authentication failed — check username/password (or SSH key setup for --pubkey)")
    except Exception as e:
        die(f"could not connect: {e}")

    try:
        sftp = client.open_sftp()
        remote_dirs_made = set()

        for i, (local_path, relpath) in enumerate(files, 1):
            remote_path = args.remote_dir.rstrip("/") + "/" + relpath
            remote_subdir = os.path.dirname(remote_path)
            if remote_subdir not in remote_dirs_made:
                sftp_makedirs(sftp, remote_subdir)
                remote_dirs_made.add(remote_subdir)

            sftp.put(local_path, remote_path)
            print(f"  [{i}/{len(files)}] {relpath}")

        sftp.close()
    finally:
        client.close()

    log(f"DONE — {len(files)} file(s) copied to "
        f"{user}@{args.host}:{args.remote_dir}/")


if __name__ == "__main__":
    main()
