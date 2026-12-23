"""An incomplete SurfaceFlinger ring history must not be read as video lag."""
import runpy
from pathlib import Path

stats = runpy.run_path(str(Path(__file__).resolve().parents[1]/"tools/media-present.py"))["stats"]
lines = [
    "LAYER test", "sample 0", "8333333", "1 1000000 2", "2 17000000 3",
    "3 9223372036854775807 4", "sample 1", "2 17000000 3", "3 33000000 4",
    "4 97000000 5", "5 201000000 6",
]
result = stats(lines)
assert result["presents"] == 5 and result["max_ms"] == 104
assert result["over_50ms"] == 2 and result["over_100ms"] == 1
for broken in [lines[:7]+lines[8:], lines+["LAYER different"], lines[:6]]:
    try:
        stats(broken)
    except ValueError:
        continue
    raise AssertionError("accepted incomplete or ambiguous presentation history")
print("SurfaceFlinger timestamps, overlap and dropped-sample checks passed")
