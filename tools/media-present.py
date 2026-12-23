"""Reduce overlapping SurfaceFlinger --latency samples for one video layer.

Input is text with a "LAYER <name>" header and one "sample <uptime>" line
before each raw --latency snapshot. The middle column is actual presentation.
A hole between snapshots cannot be distinguished from missed frames.
"""
import json
import math
from pathlib import Path
import sys


def stats(lines):
    layers = set()
    last = set()
    current = set()
    frames = {}
    snapshots = 0
    for line in [*lines, "sample end"]:
        fields = line.split()
        if line.startswith("LAYER "):
            layers.add(line.strip())
        elif line.startswith("sample "):
            if current:
                if last and current.isdisjoint(last):
                    raise ValueError("capture gap between non-overlapping snapshots")
                snapshots += 1
                last, current = current, set()
        elif len(fields) == 3 and all(v.isdecimal() for v in fields):
            requested, presented, _ = map(int, fields)
            if requested and 0 < presented < 2**63 - 1:
                current.add(requested)
                frames[requested] = presented

    times = sorted(set(frames.values()))
    if len(layers) != 1 or snapshots < 2 or len(times) < 3:
        raise ValueError("need consecutive samples from one active layer")
    ms = sorted((b-a) / 1e6 for a, b in zip(times, times[1:]))
    duration = (times[-1] - times[0]) / 1e9

    def percentile(p):
        return round(ms[math.ceil(len(ms) * p)-1], 3)

    return dict(snapshots=snapshots, presents=len(times), duration_s=round(duration, 3),
                fps=round((len(times)-1)/duration, 2), median_ms=percentile(0.5),
                p95_ms=percentile(0.95), p99_ms=percentile(0.99), max_ms=percentile(1),
                over_50ms=sum(g > 50 for g in ms), over_100ms=sum(g > 100 for g in ms))


if __name__ == "__main__":
    print(json.dumps(stats(Path(sys.argv[1]).read_text().splitlines()), indent=2))
