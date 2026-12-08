#!/usr/bin/env python3
"""
param.py — regenerate a strategy's P_outs/p_<n>.txt hex blob from its
Params/params_<n>.txt frontend schema.

Usage:
    python3 param.py 1        # v1
    python3 param.py 2        # v2
    ...
    python3 param.py sk       # Skew (also accepts "skew")

For the chosen strategy it:
  1. Copies ./Params/params_<n>.txt -> ./params.txt
  2. Runs paramBinaryConvert.sh (xxd -i params.txt >& params.out), which
     lives at the repo root (two levels up from this file).
  3. Extracts params.out from the opening '{' through the end (stripping
     the "unsigned char params_txt[] = " prefix xxd -i adds on that first
     line) and writes it to ./P_outs/p_<n>.txt — the exact form
     build_deploy.py expects to splice into externalInterface.cpp.
"""
import sys
import os
import shutil
import subprocess

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))          # .../src/StrategyEngine
ROOT       = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))  # repo root
CONVERT_SH = os.path.join(ROOT, "paramBinaryConvert.sh")
PARAMS_TXT = os.path.join(SCRIPT_DIR, "params.txt")
PARAMS_OUT = os.path.join(SCRIPT_DIR, "params.out")

# arg -> (Params/ input filename, P_outs/ output filename)
STRATS = {
    "1":    ("params_v1.txt",   "p_v1.txt"),
    "2":    ("params_v2.txt",   "p_v2.txt"),
    "3":    ("params_v3.txt",   "p_v3.txt"),
    "4":    ("params_v4.txt",   "p_v4.txt"),
    "5":    ("params_v5.txt",   "p_v5.txt"),
    "5s":   ("params_v5_stocks.txt", "p_v5_stocks.txt"),
    "sk":   ("params_skew.txt", "p_sk.txt"),
    "skew": ("params_skew.txt", "p_sk.txt"),
    "cas":  ("params_cas.txt",  "p_cas.txt"),
}


def die(msg):
    print(f"\n[param.py] ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in STRATS:
        die(f"usage: python3 param.py <{'|'.join(sorted(set(STRATS)))}>")

    arg = sys.argv[1]
    params_name, pout_name = STRATS[arg]
    params_src = os.path.join(SCRIPT_DIR, "Params", params_name)
    pout_dst   = os.path.join(SCRIPT_DIR, "P_outs", pout_name)

    if not os.path.exists(params_src):
        die(f"input not found: {params_src}")
    if not os.path.exists(CONVERT_SH):
        die(f"paramBinaryConvert.sh not found: {CONVERT_SH}")

    # 1. Copy Params/params_<n>.txt -> params.txt
    shutil.copy2(params_src, PARAMS_TXT)
    print(f"[param.py] cp {os.path.relpath(params_src, SCRIPT_DIR)} -> params.txt")

    # 2. Run paramBinaryConvert.sh (xxd -i params.txt >& params.out), with
    #    cwd=SCRIPT_DIR so its bare relative "params.txt"/"params.out" land
    #    right next to Params/ and P_outs/, regardless of the script's own
    #    location two directories up.
    print(f"[param.py] running {CONVERT_SH} (cwd={SCRIPT_DIR})")
    result = subprocess.run(["bash", CONVERT_SH], cwd=SCRIPT_DIR)
    if result.returncode != 0:
        die(f"paramBinaryConvert.sh exited with code {result.returncode}")
    if not os.path.exists(PARAMS_OUT):
        die(f"expected output not found: {PARAMS_OUT}")

    # 3. Extract from the opening '{' onward, write to P_outs/p_<n>.txt.
    #    xxd -i emits: unsigned char params_txt[] = {\n  0x.., ...\n};\n
    #    unsigned int params_txt_len = N;\n — strip everything before '{'
    #    on the array-declaration line; keep every line after verbatim.
    lines = open(PARAMS_OUT, encoding="utf-8").read().splitlines()
    out_lines = []
    started = False
    for line in lines:
        if not started:
            idx = line.find("{")
            if idx == -1:
                continue
            out_lines.append(line[idx:])
            started = True
        else:
            out_lines.append(line)
    if not started:
        die(f"no '{{' found in {PARAMS_OUT} — unexpected xxd -i output")

    blob = "\n".join(out_lines) + "\n"
    open(pout_dst, "w", encoding="utf-8").write(blob)
    print(f"[param.py] wrote {os.path.relpath(pout_dst, SCRIPT_DIR)} "
          f"({len(out_lines)} lines)")


if __name__ == "__main__":
    main()
