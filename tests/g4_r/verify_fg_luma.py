"""Check Room screenrecord clips for dev.14-style brightness jumps.

Use only 1400x630 landscape recordings with the drawer closed, camera still,
no cuts/fades or lightning. Use --pan for continuous camera rotation.
Cross-check FG_PRESENT independently in logcat.
"""
import argparse
import json
from pathlib import Path

import av
import numpy as np


def measure(path, pan=False):
    times, luma = [], []
    with av.open(str(path)) as video:
        for frame in video.decode(video=0):
            if (frame.width, frame.height) != (1400, 630):
                raise ValueError("Expected a 1400x630 screenrecord clip")
            # Sample the 8-bit Y plane within gameplay, excluding the FPS bar,
            # side borders and most of the touch overlay. No RGB conversion.
            y = frame.to_ndarray(format="yuv420p")[66:585:3, 265:1120:3]
            times.append(float(frame.time))
            luma.append(float(y.mean()))
    if len(times) < 60 or times[-1] - times[0] < 3:
        raise ValueError("Need at least 60 frames spanning 3 seconds")
    step = np.diff(luma)
    delta = np.abs(step)
    # A camera turn changes the mean as objects move in and out of view.
    # Count only the part immediately reversed on the following frame.
    reversal = np.where(step[:-1] * step[1:] < 0, np.minimum(delta[:-1], delta[1:]), 0.)
    reversal_p95 = float(np.percentile(reversal, 95))
    # An 8-level whole-region step is well above idle grain but far below
    # the repeated ~41-level steps in the dev.14 reproduction.
    jumps = int(np.count_nonzero(delta >= 8))
    return dict(clip=path.name, frames=len(luma), seconds=round(times[-1]-times[0], 3),
                y_min=round(min(luma), 3), y_max=round(max(luma), 3),
                step_median=round(float(np.median(delta)), 3),
                step_p95=round(float(np.percentile(delta, 95)), 3),
                step_max=round(float(delta.max()), 3), jumps_ge_8=jumps,
                reversal_p95=round(reversal_p95, 3),
                reversals_gt_1=int(np.count_nonzero(reversal > 1)),
                passed=min(luma) > 20 and (reversal_p95 < 1 if pan else jumps == 0))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pan", action="store_true", help="Check reversals during camera motion")
    parser.add_argument("clips", type=Path, nargs="+")
    args = parser.parse_args()
    results = [measure(path, args.pan) for path in args.clips]
    print(json.dumps(results, indent=2))
    raise SystemExit(0 if all(r["passed"] for r in results) else 1)
