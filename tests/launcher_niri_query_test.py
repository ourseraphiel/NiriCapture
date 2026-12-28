#!/usr/bin/env python3
"""A hung or flooding `niri msg` must fail the launcher instead of stalling it."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def main():
    launcher = sys.argv[1]
    cases = {
        "hung niri": ("#!/bin/sh\nexec sleep 60\n", "timed out"),
        "flooding niri": ("#!/bin/sh\nexec head -c 67108864 /dev/zero\n", "too much output"),
    }
    failures = 0
    for name, (script, expected) in cases.items():
        with tempfile.TemporaryDirectory(prefix="launcher-niri-") as tmp:
            niri = Path(tmp) / "niri"
            niri.write_text(script)
            niri.chmod(0o755)
            notify = Path(tmp) / "notify-send"
            notify.write_text("#!/bin/sh\n")
            notify.chmod(0o755)
            env = dict(os.environ, PATH=f"{tmp}:/usr/bin:/bin", HOME=tmp,
                       XDG_CONFIG_HOME=tmp, XDG_STATE_HOME=tmp, XDG_RUNTIME_DIR=tmp)
            start = time.monotonic()
            try:
                result = subprocess.run([launcher], env=env, capture_output=True, text=True, timeout=20)
            except subprocess.TimeoutExpired:
                print(f"FAIL: {name}: launcher still running after 20 s")
                failures += 1
                continue
            if result.returncode == 0 or expected not in result.stderr:
                print(f"FAIL: {name}: exit {result.returncode} after {time.monotonic() - start:.1f} s: {result.stderr!r}")
                failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
