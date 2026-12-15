#!/usr/bin/env python3
"""Check the installed UI name and launcher's default-discovery help text."""

from pathlib import Path
import subprocess
import sys


def main():
    launcher = Path(sys.argv[1]).resolve()
    ui = Path(sys.argv[2]).resolve()
    assert ui.name == "niricapture-ui", ui.name

    result = subprocess.run(
        [launcher, "--help"],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    assert "default: sibling niricapture-ui" in result.stdout, result.stdout
    assert "hyprcapture-ui" not in result.stdout, result.stdout
    print("launcher discovery contract tests passed")


if __name__ == "__main__":
    main()
