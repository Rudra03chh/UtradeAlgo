#!/usr/bin/env python3
"""
tools/gen_configs.py — regenerate configs/<key>.cfg from each strategy's OWN
frontend_params.h.

That header's X-macro list is the single source of truth for a strategy's
frontend params:

    F(SIGNED_LONG, lotSize, 65)   /* comment */

Hand-writing the configs (or worse, copying one strategy's config to another)
silently gives a strategy fields it never reads and omits ones it needs — which
is exactly how GS4 ended up resolving qty=0 and never placing an order. So we
read the list straight out of the header, with its real defaults.

    python3 tools/gen_configs.py            # rewrite every config
    python3 tools/gen_configs.py gs5 skew   # just these

Params the RUNNER supplies are skipped: symbolIdCE / symbolIdPE / entrySymId are
resolved from the chain at `atm` (see harness/Registry.h), and squareoffXxx is
emitted as the bare key `squareoff`.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))   # repo root
CFG = os.path.join(HERE, "..", "configs")

# key -> (strategy dir, param suffix, id, notes)
STRATS = {
    "gs1":  ("GammaShorting_v1", "GammaShortingv1", 4),
    "gs2":  ("GammaShorting_v2", "GammaShortingv2", 5),
    "gs3":  ("GammaShorting_v3", "GammaShortingv3", 6),
    "gs4":  ("GammaShorting_v4", "GammaShortingv4", 7),
    "gs5":  ("GammaShorting_v5", "GammaShortingv5", 8),
    "skew": ("Skew",             "Skew",            3),
}

# Fields the runner fills in itself — never written to the config.
RUNNER_OWNED = {"symbolIdCE", "symbolIdPE", "entrySymId"}

# Overrides applied on top of the header defaults, with the reason.
OVERRIDES = {
    # strikeStep is read as PAISE by every GammaShorting signal block
    # (`step = strikeStep / 100.0`, and `(int)(strikeStep / 100)` for the ladder),
    # despite the "/* rupees */" comment in the header. The compiled default of 50
    # yields (int)(50/100) == 0 and collapses the whole chain onto one strike.
    # Skew reads its strikeStep as RUPEES, so it is left alone.
    ("gs1", "strikeStep"): (5000, "PAISE, not rupees - see gen_configs.py"),
    ("gs2", "strikeStep"): (5000, "PAISE, not rupees - see gen_configs.py"),
    ("gs3", "strikeStep"): (5000, "PAISE, not rupees - see gen_configs.py"),
    ("gs4", "strikeStep"): (5000, "PAISE, not rupees - see gen_configs.py"),
    ("gs5", "strikeStep"): (5000, "PAISE, not rupees - see gen_configs.py"),
}

F_RE = re.compile(
    r"""F\(\s*\w+\s*,\s*(?P<name>\w+)\s*,\s*(?P<def>-?\d+)\s*\)   # F(TYPE, name, default)
        (?:\s*/\*(?P<cmt>.*?)\*/)?                                # optional /* comment */
    """,
    re.VERBOSE,
)

RUN_SETTINGS = """
# ── Run settings (simulator only; never sent to the strategy) ─────────────────
underlying  = NIFTY
atm         = {atm}
spot        = {spot}
strikes     = {strikes}          # strikes each side of atm
step        = 50                 # strike ladder, RUPEES
expiryDays  = 14

ticks       = 600                # number of market snapshots
tickMs      = 100                # simulated time PER TICK.
                                 #   tickMs = 0  compresses the whole
                                 #   startHour..endHour session across `ticks` —
                                 #   use it to reach a 15:20 EOD exit in a short run.
                                 # For a FULL DAY at a real tick rate, see below.

# ── Full-day runs ─────────────────────────────────────────────────────────────
# 09:20 -> 15:25 is 21,900 s, so at a 10ms grid that is 2,190,000 ticks:
#
#   ./bin/run {key} --ticks 2190000 --tickMs 10 --quiet 1 --mdMode traded --noise 0.16
#
# quiet + mdMode=traded are NOT optional at that size:
#   quiet=1        the blocks log several lines per symbol per tick; a full day
#                  otherwise emits ~10^8-10^9 log lines.
#   mdMode=traded  _collect() re-runs every block for EVERY symbol it is ticked
#                  with. Ticking all 51 legs costs 51x per snapshot (~112M
#                  callbacks/day) for the same decisions, since the strategies
#                  re-read the chain on each call anyway.
# With both: ~18 s and <10 MB for the full day. Without: hours, and a huge log.
quiet       = 0                  # 1 = discard the strategy's debug log
mdMode      = all                # all | traded  (see above)

vol         = 0.15
rate        = 0.065
spread      = 0.05               # HALF-spread, RUPEES, ABSOLUTE (not a % of mid).
                                 # GS5 picks each leg's ASK/BID role from the
                                 # CE/PE spread RATIO; a proportional spread makes
                                 # that ratio track the price ratio and only one
                                 # leg would ever rest.

# Per-TICK spot sigma, in rupees. This must scale with sqrt(tickMs) or the random
# walk explodes: a ~240-point daily move is  240/sqrt(ticks)  per tick, i.e.
#   100ms grid (219k ticks/day) -> ~0.5      10ms grid (2.19M ticks/day) -> ~0.16
noise       = 1.2
drift       = 0
seed        = 42

# Per-tick probability that an aggressive counterparty LIFTS a resting offer.
# A leg resting AT the ask (GS5's entry) can never be reached by the book's
# own bid, and the exit block chases it back to the ask every tick — so it only
# fills when someone crosses. At 0, such a strategy correctly rests forever.
liquidity   = 0.25

startHour   = 9                  # the simulated clock starts here
startMin    = 20
endHour     = 15                 # only used when tickMs = 0
endMin      = 25
"""


def parse_params(path):
    src = open(path, encoding="utf-8", errors="replace").read()
    # Drop commented-out lines so old //-ed param lists don't leak in.
    src = "\n".join(l for l in src.splitlines() if not l.strip().startswith("//"))
    out = []
    for m in F_RE.finditer(src):
        name = m.group("name")
        default = int(m.group("def"))
        cmt = (m.group("cmt") or "").strip()
        out.append((name, default, cmt))
    return out


def write_config(key):
    sdir, suffix, sid = STRATS[key]
    hdr = os.path.join(ROOT, "strategies", sdir, "frontend_params.h")
    params = parse_params(hdr)
    if not params:
        print(f"  !! {key}: no F(...) params found in {hdr}")
        return

    lines = []
    lines.append(f"# configs/{key}.cfg — {sdir}  (id {sid}, params suffixed \"{suffix}\")")
    lines.append("#")
    lines.append(f"#   ./bin/run {key}")
    lines.append(f"#   ./bin/run {key} --qty 650 --ticks 4000     # any key here can be overridden")
    lines.append("#")
    lines.append("# GENERATED by tools/gen_configs.py from")
    lines.append(f"#   strategies/{sdir}/frontend_params.h")
    lines.append("# Field names are exactly as that header declares them, WITHOUT the strategy")
    lines.append(f"# suffix — the runner appends it, so `lotSize` arrives as `lotSize{suffix}`.")
    lines.append("# The anchor contract (symbolIdCE/PE, entrySymId) is resolved by the runner")
    lines.append("# from the chain at `atm`; add it here to pin to a real contract id.")
    lines.append("")
    lines.append("# ── Frontend params ──────────────────────────────────────────────────────────")

    width = max(len(n) for n, _, _ in params) + 1
    for name, default, cmt in params:
        if name in RUNNER_OWNED:
            continue
        key_out = "squareoff" if name.startswith("squareoff") else name
        note = ""
        ov = OVERRIDES.get((key, name))
        if ov:
            default, why = ov
            note = f"  # {why}" + (f" ({cmt})" if cmt else "")
        elif cmt:
            note = f"  # {cmt}"
        lines.append(f"{key_out:<{width}}= {default}{note}")

    strikes = 25 if key == "skew" else 12   # skew scans far wings for a 0.25-delta strike
    lines.append(RUN_SETTINGS.format(atm=24000, spot=24000, strikes=strikes, key=key))

    path = os.path.join(CFG, f"{key}.cfg")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    n = sum(1 for n_, _, _ in params if n_ not in RUNNER_OWNED)
    print(f"  wrote configs/{key}.cfg  ({n} params from {sdir}/frontend_params.h)")


if __name__ == "__main__":
    os.makedirs(CFG, exist_ok=True)
    keys = sys.argv[1:] or list(STRATS)
    for k in keys:
        if k not in STRATS:
            print(f"  !! unknown strategy '{k}'")
            continue
        write_config(k)