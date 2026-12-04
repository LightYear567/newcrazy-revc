"""Summarise reVC-beach-event.log after a playtest.

The telemetry line written every 5 s now carries, next to the old counters:
    step=  whole frame time (CTimer, non-clipped)
    avg=   EMA of the frame time
    p95=   94th percentile of the last 64 frames (the governor's input)
    sim=   CBeachNightlife::Update() cost of that frame (QPC)
    rdr=   CBeachNightlife::RenderCrowd() cost of that frame (QPC)
    cap=   full-model budget the governor currently allows

Usage:
    python analyze_beach_log.py [path-to-log]
"""
import re
import sys
import statistics


def pct(values, p):
    if not values:
        return 0.0
    s = sorted(values)
    i = min(len(s) - 1, int(len(s) * p / 100.0))
    return s[i]


def grab(line, key):
    m = re.search(r"\b%s=([-\d.]+)" % key, line)
    return float(m.group(1)) if m else None


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "reVC-beach-event.log"
    steps, sims, rdrs, p95s, caps, fulls, vis = [], [], [], [], [], [], []
    lines = 0

    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if "[beach-event]" not in line or "step=" not in line:
                continue
            lines += 1
            for key, bucket in (("step", steps), ("sim", sims), ("rdr", rdrs),
                                ("p95", p95s), ("cap", caps), ("full", fulls),
                                ("visible", vis)):
                v = grab(line, key)
                if v is not None and v >= 0:
                    bucket.append(v)

    if not steps:
        print("no telemetry samples found in", path)
        print("run the game, stand on the beach for a minute, then re-run this script")
        return

    print("samples: %d" % lines)
    print("")
    print("%-10s %8s %8s %8s %8s" % ("metric", "mean", "p50", "p95", "max"))
    for name, vals in (("frame ms", steps), ("sim ms", sims), ("render ms", rdrs),
                       ("p95 ms", p95s), ("full", fulls), ("visible", vis)):
        if vals:
            print("%-10s %8.2f %8.2f %8.2f %8.2f" % (
                name, statistics.mean(vals), pct(vals, 50), pct(vals, 95), max(vals)))

    over = sum(1 for v in steps if v > 16.7)
    print("")
    print("frames over 16.7 ms: %d / %d (%.1f%%)" % (over, len(steps), 100.0 * over / len(steps)))
    print("governor cap: min %d  max %d  last %d" % (min(caps), max(caps), caps[-1]) if caps else "")

    if sims and rdrs:
        print("crowd cost per frame: sim %.2f ms + render %.2f ms" % (
            statistics.mean(sims), statistics.mean(rdrs)))


if __name__ == "__main__":
    main()
