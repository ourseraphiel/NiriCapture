#!/usr/bin/env python3
"""A session file that cannot be loaded must stop the UI with an error."""

import os
import subprocess
import sys
import tempfile


def main():
    ui = sys.argv[1]
    with tempfile.TemporaryDirectory(prefix="session-file-") as tmp:
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QPA_PLATFORMTHEME="",
                   HOME=tmp, XDG_CONFIG_HOME=tmp, XDG_RUNTIME_DIR=tmp)
        try:
            result = subprocess.run([ui, "--session-json-file", os.path.join(tmp, "missing.json")],
                                    env=env, capture_output=True, text=True, timeout=10)
        except subprocess.TimeoutExpired:
            print("FAIL: UI kept running without its session")
            return 1
    if result.returncode == 0 or "session file" not in result.stderr:
        print(f"FAIL: exit {result.returncode}: {result.stderr!r}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
