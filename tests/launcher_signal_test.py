#!/usr/bin/env python3
"""Exercise launcher signal forwarding, PDEATHSIG, and the bounded UI wait.

Requires a real niri + Wayland session (the launcher freezes the focused
output before spawning the UI); exits 77 (skip) otherwise. The fake UI is a
small python script that records its pid and session directory, then sleeps.
Cases: SIGTERM, SIGINT, SIGHUP, SIGKILL (PDEATHSIG), and the
NIRICAPTURE_UI_WAIT_TIMEOUT_MS deadline.
"""

import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time

FAKE_UI = """#!/usr/bin/env python3
import os, sys, time
pidfile = os.environ["FAKE_UI_PIDFILE"]
session_dir = ""
for i, arg in enumerate(sys.argv):
    if arg == "--session-json-file" and i + 1 < len(sys.argv):
        session_dir = os.path.dirname(sys.argv[i + 1])
with open(pidfile, "w") as handle:
    handle.write(f"{os.getpid()}\\n{session_dir}\\n")
time.sleep(60)
"""


def pid_alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def wait_dead(pid, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not pid_alive(pid):
            return True
        time.sleep(0.05)
    return not pid_alive(pid)


def read_fake_ui(pidfile, timeout=20.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            lines = pidfile.read_text().splitlines()
            if len(lines) >= 2 and lines[0].isdigit():
                return int(lines[0]), lines[1]
        except FileNotFoundError:
            pass
        time.sleep(0.05)
    raise AssertionError("fake UI did not record its pid")


def run_case(name, launcher, env, action, expect_returncode, expect_stderr, check_session_dir_gone):
    with tempfile.TemporaryDirectory(prefix="launcher-signal-") as tmp:
        tmp = Path(tmp)
        pidfile = tmp / "fake-ui.pid"
        fake_ui = tmp / "fake-ui.py"
        fake_ui.write_text(FAKE_UI)
        fake_ui.chmod(0o755)
        case_env = dict(env, FAKE_UI_PIDFILE=str(pidfile))
        process = subprocess.Popen(
            [launcher, "--mode", "region", "--ui", str(fake_ui)],
            env=case_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        ui_pid = None
        session_dir = ""
        try:
            ui_pid, session_dir = read_fake_ui(pidfile)
            assert pid_alive(ui_pid), "fake UI not running"
            action(process.pid)
            _, stderr = process.communicate(timeout=15)
            assert process.returncode == expect_returncode, (name, process.returncode, stderr)
            if expect_stderr:
                assert expect_stderr in stderr, (name, stderr)
            assert wait_dead(ui_pid), (name, "UI still alive", ui_pid)
            if check_session_dir_gone:
                assert session_dir and not Path(session_dir).exists(), (name, "session dir left", session_dir)
            print(f"PASS {name}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            if ui_pid is not None and pid_alive(ui_pid):
                os.kill(ui_pid, signal.SIGKILL)
            if session_dir:
                shutil.rmtree(session_dir, ignore_errors=True)


def main():
    if not os.environ.get("WAYLAND_DISPLAY") or shutil.which("niri") is None:
        print("SKIP: needs a running niri/Wayland session")
        return 77
    launcher = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="launcher-signal-config-") as tmp:
        config = Path(tmp) / "config.ini"
        config.write_text("save = false\nclipboard = false\nshow_thumbnail = false\nscreenshot_notification = false\n")
        notify = Path(tmp) / "notify-send"
        notify.write_text("#!/bin/sh\n")
        notify.chmod(0o755)
        env = dict(os.environ, NIRICAPTURE_CONFIG=str(config), PATH=tmp + os.pathsep + os.environ["PATH"])
        env.pop("NIRICAPTURE_UI_WAIT_TIMEOUT_MS", None)
        run_case("sigterm", launcher, env, lambda pid: os.kill(pid, signal.SIGTERM), 128 + signal.SIGTERM, "received signal", True)
        run_case("sigint", launcher, env, lambda pid: os.kill(pid, signal.SIGINT), 128 + signal.SIGINT, "received signal", True)
        run_case("sighup", launcher, env, lambda pid: os.kill(pid, signal.SIGHUP), 128 + signal.SIGHUP, "received signal", True)
        # SIGKILL cannot run launcher cleanup; PDEATHSIG must still kill the UI.
        run_case("sigkill-pdeathsig", launcher, env, lambda pid: os.kill(pid, signal.SIGKILL), -signal.SIGKILL, None, False)
        timeout_env = dict(env, NIRICAPTURE_UI_WAIT_TIMEOUT_MS="800")
        run_case("ui-wait-timeout", launcher, timeout_env, lambda pid: None, 1, "did not exit within 800 ms", True)
    print("PASS all launcher signal cases")
    return 0


if __name__ == "__main__":
    sys.exit(main())
