#!/usr/bin/env python3
"""
build_deploy.py — one-shot "select strategy, build, version, deploy" helper.

Usage:
    python3 build_deploy.py <strategy>        # 1 2 3 4 5 6 sk
    python3 build_deploy.py 5
    python3 build_deploy.py sk
    python3 build_deploy.py 5 --dry-run       # edit a temp copy, show what
                                              # would change, don't build/deploy

For the chosen strategy it:
  1. Splices that strategy's P_outs/p_*.txt (already in the exact
     `{ 0x.., ... }; unsigned int params_txt_len = N;` form) into
     externalInterface.cpp, replacing the region from the `{` on the
     `char params_txt[]` line through the `params_txt_len` line.
  2. Uncomments ONLY that strategy's block-activation lines
     (auto* <var> = ...; sb->addSignal/Hedge/Decision/Exit; sb->setLotSize)
     and comments out every other strategy's block.
  3. Runs the project build (`bash install.sh`).
  4. Renames  ./bin/libStrategyEngine.so -> ./bin/libSE_<strat>_v<version>.so
  5. Copies that .so into the muTrade deploy dir.
  6. Puts the .so filename on the clipboard.
  7. Bumps the per-strategy version counter for next time.

Version scheme: per-strategy counter N (starts at 0) -> "9.0.<N>".
Change VERSION_PREFIX below if you want a different base.
"""
import sys
import os
import re
import subprocess
import json
import time
import shutil

# ── Paths (resolved relative to THIS script, so it works from any cwd) ─────────
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))            # .../src/StrategyEngine2
ROOT       = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))  # .../SampleCode-I20_Rocky9
EXT_CPP    = os.path.join(SCRIPT_DIR, "externalInterface.cpp")
POUTS_DIR  = os.path.join(SCRIPT_DIR, "P_outs")   # pre-hex-dumped frontend blobs
STATE_FILE = os.path.join(SCRIPT_DIR, ".build_deploy_state.json")
BIN        = os.path.join(ROOT, "bin")
SO_BUILT   = os.path.join(BIN, "libStrategyEngine.so")
DEPLOY_DIR = os.path.abspath(os.path.join(ROOT, "..","..","..",
                                          "muTrade_3.0_Linux_Converge"))
INSTALL_SH = os.path.join(ROOT, "install.sh")

VERSION_PREFIX = "18.0"   # filename version is f"{VERSION_PREFIX}.{counter}"

# ── Strategy table: arg -> (signal_var, filename_token, P_outs blob file) ──────
STRATS = {
    "1":    ("gsSignal",  "1",  "p_v1.txt"),
    "2":    ("gs2Signal", "2",  "p_v2.txt"),
    "3":    ("gs3Signal", "3",  "p_v3.txt"),
    "4":    ("gs4Signal", "4",  "p_v4.txt"),
    "5":    ("gs5Signal", "5",  "p_v5.txt"),
    "5s":   ("gs5StocksSignal", "5s", "p_v5_stocks.txt"),
    "sk":   ("skSignal",  "sk", "p_sk.txt"),
    "skew": ("skSignal",  "sk", "p_sk.txt"),
    "cas":  ("casSignal", "cas", "p_cas.txt"),
}
ALL_VARS = ["gsSignal", "gs2Signal", "gs3Signal", "gs4Signal",
            "gs5Signal", "skSignal", "gs5StocksSignal", "casSignal"]


def die(msg):
    print(f"\n[build_deploy] ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


# ── 1. Splice the P_outs frontend blob into externalInterface.cpp ──────────────
def embed_params(text: str, pout_path: str) -> str:
    # P_outs/p_*.txt already IS the exact region body:
    #   {
    #     0x.., 0x.., ...
    #   };
    #   unsigned int params_txt_len = N;
    # so just keep the "char params_txt[] = " prefix and splice it in verbatim.
    blob = open(pout_path, encoding="utf-8").read().strip()
    if not blob.startswith("{") or "params_txt_len" not in blob:
        die(f"{pout_path} is not a valid frontend blob "
            f"(expected '{{ 0x.. }}; unsigned int params_txt_len = N;')")
    new_region = "    char params_txt[] = " + blob
    pattern = re.compile(
        r"[ \t]*char params_txt\[\] = \{.*?unsigned int params_txt_len = \d+;",
        re.DOTALL)
    if not pattern.search(text):
        die("could not find the params_txt[] { ... } params_txt_len block in "
            "externalInterface.cpp")
    return pattern.sub(lambda _m: new_region, text, count=1)


# ── 2. Comment/uncomment strategy activation blocks ────────────────────────────
def _is_commented(line: str) -> bool:
    return re.match(r"^\s*//", line) is not None


def _comment(line: str) -> str:
    if _is_commented(line):
        return line
    m = re.match(r"^(\s*)(.*)$", line)
    return f"{m.group(1)}// {m.group(2)}"


def _uncomment(line: str) -> str:
    return re.sub(r"^(\s*)//\s?", r"\1", line, count=1)


def _activation_var(line: str):
    """Return the signal-var this line belongs to, if it's an activation line."""
    if "sb->" not in line and "auto*" not in line and "auto *" not in line:
        return None
    for v in ALL_VARS:
        if v in line:
            return v
    return None


def toggle_blocks(text: str, target_var: str):
    lines = text.split("\n")
    out, uncommented, commented = [], 0, 0
    for line in lines:
        v = _activation_var(line)
        if v is None:
            out.append(line)
            continue
        if v == target_var:
            new = _uncomment(line)
            if new != line:
                uncommented += 1
            out.append(new)
        else:
            new = _comment(line)
            if new != line:
                commented += 1
            out.append(new)
    return "\n".join(out), uncommented, commented


# ── Version state ──────────────────────────────────────────────────────────────
def load_state() -> dict:
    if os.path.exists(STATE_FILE):
        try:
            return json.load(open(STATE_FILE))
        except Exception:
            return {}
    return {}


def save_state(state: dict):
    json.dump(state, open(STATE_FILE, "w"), indent=2)


# ── Clipboard ──────────────────────────────────────────────────────────────────
def copy_to_clipboard(text: str) -> bool:
    for cmd in (["xclip", "-selection", "clipboard"],
                ["xsel", "--clipboard", "--input"],
                ["wl-copy"]):
        if shutil.which(cmd[0]):
            try:
                subprocess.run(cmd, input=text.encode(), check=True)
                print(f"[build_deploy] clipboard <- {text}  (via {cmd[0]})")
                return True
            except Exception:
                continue
    print(f"[build_deploy] (no clipboard tool found — install xclip/xsel/wl-copy) "
          f"filename: {text}")
    return False


def main():
    args = [a for a in sys.argv[1:]]
    dry_run = "--dry-run" in args
    args = [a for a in args if a != "--dry-run"]
    if len(args) != 1 or args[0] not in STRATS:
        die(f"usage: python3 build_deploy.py <{'|'.join(sorted(set(STRATS)))}> "
            f"[--dry-run]")

    arg = args[0]
    signal_var, token, pout_file = STRATS[arg]
    pout_path = os.path.join(POUTS_DIR, pout_file)
    if not os.path.exists(pout_path):
        die(f"P_outs blob not found: {pout_path}")
    if not os.path.exists(EXT_CPP):
        die(f"externalInterface.cpp not found: {EXT_CPP}")

    print(f"[build_deploy] strategy={arg}  var={signal_var}  frontend={pout_file}")

    # 1 + 2: rewrite externalInterface.cpp (splice P_outs blob, toggle blocks)
    original = open(EXT_CPP, encoding="utf-8").read()
    edited = embed_params(original, pout_path)
    edited, unc, com = toggle_blocks(edited, signal_var)
    print(f"[build_deploy] blocks: uncommented {unc} line(s) for {signal_var}, "
          f"commented {com} other line(s)")

    if dry_run:
        tmp = EXT_CPP + ".dryrun"
        open(tmp, "w", encoding="utf-8").write(edited)
        print(f"[build_deploy] DRY RUN — wrote {tmp}. Diff vs original:")
        subprocess.run(["diff", "-u", EXT_CPP, tmp])
        os.remove(tmp)
        print("[build_deploy] dry run complete — no build/deploy performed.")
        return

    shutil.copy2(EXT_CPP, EXT_CPP + ".bak")
    open(EXT_CPP, "w", encoding="utf-8").write(edited)
    print(f"[build_deploy] wrote {EXT_CPP} (backup: externalInterface.cpp.bak)")

    # 3: build via install.sh
    if not os.path.exists(INSTALL_SH):
        die(f"install.sh not found: {INSTALL_SH}")
    start = time.time()
    print(f"[build_deploy] building: bash install.sh  (cwd={ROOT})")
    subprocess.run(["sudo","bash", "install.sh"], cwd=ROOT)
    subprocess.run(["sudo", "chown", "-R", f"{os.getuid()}:{os.getgid()}",
                    os.path.join(ROOT, "build"), BIN])

    # Success = OUR .so got (re)built, regardless of other targets in `make all`.
    if not os.path.exists(SO_BUILT) or os.path.getmtime(SO_BUILT) < start:
        die(f"{SO_BUILT} was not rebuilt — check the build output above. "
            f"externalInterface.cpp.bak has the previous version.")
    print(f"[build_deploy] build OK — {SO_BUILT}")

    # 4 + 5 + 6: version, rename, deploy, clipboard
    state = load_state()
    counter = int(state.get(arg, 0))
    version = f"{VERSION_PREFIX}.{counter}"
    soname = f"libSE_{token}_v{version}.so"
    so_out = os.path.join(BIN, soname)

    shutil.move(SO_BUILT, so_out)
    print(f"[build_deploy] mv  {os.path.relpath(SO_BUILT, ROOT)} -> "
          f"{os.path.relpath(so_out, ROOT)}")

    if not os.path.isdir(DEPLOY_DIR):
        die(f"deploy dir not found: {DEPLOY_DIR}")
    shutil.copy2(so_out, os.path.join(DEPLOY_DIR, soname))
    print(f"[build_deploy] cp  bin/{soname} -> {DEPLOY_DIR}/")

    copy_to_clipboard(soname)

    # 7: bump counter for next run
    state[arg] = counter + 1
    save_state(state)
    print(f"[build_deploy] DONE  strategy={arg}  version={version}  file={soname}  "
          f"(next version={VERSION_PREFIX}.{counter + 1})")


if __name__ == "__main__":
    main()
