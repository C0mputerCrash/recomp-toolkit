"""Compare Switch frame-timing logs from matched OpenGL and deko3d runs."""

import argparse
import json
from pathlib import Path
import re


TIMING = re.compile(
    r"\[frame-timing\] frames=(\d+) avg_ms=([\d.]+) p50_ms=([\d.]+) "
    r"p95_ms=([\d.]+) max_ms=([\d.]+)"
)


def read_windows(path, skip, limit):
    windows = []
    with path.open(encoding="utf-8-sig", errors="replace") as log:
        for line in log:
            match = TIMING.search(line)
            if match:
                frames = int(match[1])
                if frames:
                    windows.append(dict(frames=frames, avg_ms=float(match[2]),
                                        p50_ms=float(match[3]), p95_ms=float(match[4]),
                                        max_ms=float(match[5])))
    return windows[skip:None if limit is None else skip + limit]


def summarize(windows):
    frames = sum(w["frames"] for w in windows)
    if not frames:
        raise ValueError("No frame-timing windows selected")
    return dict(windows=len(windows), frames=frames,
                avg_ms=sum(w["frames"] * w["avg_ms"] for w in windows) / frames,
                max_ms=max(w["max_ms"] for w in windows),
                window_p95_ms=[w["p95_ms"] for w in windows])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gl", required=True, type=Path)
    parser.add_argument("--deko", required=True, type=Path)
    parser.add_argument("--skip-gl", type=int, default=0)
    parser.add_argument("--skip-deko", type=int, default=0)
    parser.add_argument("--windows", type=int)
    args = parser.parse_args()
    if min(args.skip_gl, args.skip_deko) < 0 or (args.windows is not None and args.windows < 1):
        parser.error("Skip counts must be nonnegative and windows must be positive")
    try:
        gl = summarize(read_windows(args.gl, args.skip_gl, args.windows))
        deko = summarize(read_windows(args.deko, args.skip_deko, args.windows))
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if not gl["avg_ms"] or not deko["avg_ms"]:
        parser.error("Frame times must be positive")
    if args.windows is not None and min(gl["windows"], deko["windows"]) < args.windows:
        parser.error("Both logs must contain the requested number of windows after skipping")
    print(json.dumps(dict(opengl=gl, deko3d=deko,
                          speedup=gl["avg_ms"] / deko["avg_ms"]), indent=2))


if __name__ == "__main__":
    main()
