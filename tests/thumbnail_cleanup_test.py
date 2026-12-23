#!/usr/bin/env python3
"""A closed thumbnail must not leave screenshot copies in the runtime directory."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

SAMPLE = Path(__file__).resolve().parent.parent / "resources/ocr-probe.png"


def main():
    ui = sys.argv[1]
    failures = 0
    with tempfile.TemporaryDirectory(prefix="thumbnail-cleanup-") as tmp:
        tmp = Path(tmp)
        root = tmp / f"niricapture-{os.getuid()}"
        root.mkdir(mode=0o700)
        saved = tmp / "saved.png"
        env = dict(os.environ, XDG_RUNTIME_DIR=str(tmp), HOME=str(tmp), QT_QPA_PLATFORM="minimal",
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        # With save = true the preview is a scaled copy next to the saved file;
        # with save = false the only file is a private full-size one.
        for name, target in (("thumbnail-preview.png", saved), ("thumbnail-full.png", None)):
            shutil.copy(SAMPLE, saved)
            source = root / name
            shutil.copy(SAMPLE, source)
            result = subprocess.run([ui, "--thumbnail-window", str(source), "--thumbnail-target", str(target or source),
                                     "--thumbnail-timeout-ms", "200"], env=env, capture_output=True, text=True, timeout=15)
            if result.returncode != 0:
                print(f"FAIL {name}: exit {result.returncode}: {result.stderr}")
                failures += 1
            if source.exists():
                print(f"FAIL {name}: left in the runtime directory")
                failures += 1
            if not saved.exists():
                print(f"FAIL {name}: the saved screenshot was removed")
                failures += 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
