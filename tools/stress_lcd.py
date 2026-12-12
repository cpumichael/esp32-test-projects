#!/usr/bin/env python3
"""Record JSON lines for equal-length idle, viewer and continuous screenshot runs."""
import argparse
import subprocess
import json
import time


def run(host, seconds, mode):
    def fetch(path):
        return subprocess.check_output(["curl", "-fsS", "--max-time", "6", f"http://{host}/{path}"])

    start = next_stats = next_image = time.monotonic()
    errors = images = 0
    while time.monotonic() - start < seconds:
        now = time.monotonic()
        try:
            if now >= next_stats:
                next_stats = now + 2
                stats = json.loads(fetch("api/stats"))
                print(json.dumps(dict(mode=mode, elapsed=now-start, stats=stats)), flush=True)
            elif mode != "idle" and now >= next_image:
                next_image = now + (1 if mode == "viewer" else 0)
                bmp = fetch("screenshot.bmp")
                if len(bmp) != 153666 or bmp[:2] != b"BM":
                    raise ValueError("invalid screenshot")
                images += 1
            else:
                time.sleep(.02)
        except (OSError, ValueError, subprocess.CalledProcessError) as exc:
            print(json.dumps(dict(mode=mode, error=str(exc))), flush=True)
            errors += 1
            time.sleep(.1)
    elapsed = time.monotonic() - start
    print(json.dumps(dict(mode=mode, images=images, errors=errors, fps=images/elapsed)), flush=True)
    return errors

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--seconds", type=float, default=30, help="duration per mode")
    args = parser.parse_args()
    raise SystemExit(int(any([run(args.host, args.seconds, mode)
                              for mode in ("idle", "viewer", "continuous")])))
