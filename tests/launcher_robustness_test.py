#!/usr/bin/env python3
"""Launcher failure paths, without a real niri or Wayland session.

A fake `niri` answers the output queries and a minimal fake compositor speaks
just enough of the Wayland wire protocol to serve one screencopy frame.
"""

import json
import os
from pathlib import Path
import resource
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

LOGICAL = {"x": 0, "y": 0, "width": 1, "height": 1, "scale": 1.0, "transform": "Normal"}


def string(value):
    data = value.encode() + b"\0"
    return struct.pack("<I", len(data)) + data + b"\0" * (-len(data) % 4)


class Compositor:
    """Serves wl_shm, zwlr_screencopy_manager_v1 and one wl_output per frame.

    `frames` maps output names to (width, height, stride).
    """

    def __init__(self, path, frames):
        self.frames = frames
        self.globals = {1: ("wl_shm", 1), 2: ("zwlr_screencopy_manager_v1", 3)}
        self.names = dict(enumerate(frames, 3))
        self.globals.update({name: ("wl_output", 4) for name in self.names})
        self.output_names = {}
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(str(path))
        self.server.listen(4)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def send(self, target, opcode, payload=b""):
        self.client.sendall(struct.pack("<II", target, (len(payload) + 8) << 16 | opcode) + payload)

    def serve(self):
        while True:
            try:
                self.client, _ = self.server.accept()
            except OSError:
                return
            self.serve_client()

    def serve_client(self):
        try:
            self.objects = {1: "wl_display"}
            buffer = b""
            while True:
                data, fds, _, _ = socket.recv_fds(self.client, 65536, 8)
                for fd in fds:
                    os.close(fd)
                if not data:
                    return
                buffer += data
                while len(buffer) >= 8:
                    target, word = struct.unpack_from("<II", buffer)
                    size = word >> 16
                    if len(buffer) < size:
                        break
                    self.request(target, word & 0xFFFF, buffer[8:size])
                    buffer = buffer[size:]
        except OSError:
            pass

    def request(self, target, opcode, body):
        kind = self.objects.get(target)
        if kind == "wl_display":
            new_id, = struct.unpack("<I", body)
            if opcode == 0:
                self.send(new_id, 0, struct.pack("<I", 0))
                self.send(1, 1, struct.pack("<I", new_id))
            else:
                self.objects[new_id] = "wl_registry"
                for name, (interface, version) in self.globals.items():
                    self.send(new_id, 0, struct.pack("<I", name) + string(interface) + struct.pack("<I", version))
        elif kind == "wl_registry":
            name, = struct.unpack_from("<I", body)
            new_id, = struct.unpack("<I", body[-4:])
            self.objects[new_id] = self.globals[name][0]
            if self.objects[new_id] == "wl_output":
                self.output_names[new_id] = self.names[name]
                self.send(new_id, 4, string(self.names[name]))
                self.send(new_id, 2)
        elif kind == "zwlr_screencopy_manager_v1" and opcode == 0:
            new_id, _, output = struct.unpack("<IiI", body)
            self.objects[new_id] = "frame"
            self.send(new_id, 0, struct.pack("<IIII", 1, *self.frames[self.output_names[output]]))
            self.send(new_id, 6)
        elif kind == "frame" and opcode == 0:
            self.send(target, 1, struct.pack("<I", 0))
            self.send(target, 2, struct.pack("<III", 0, 0, 0))


class Sandbox:
    def __init__(self, launcher, ui, tmp):
        self.launcher = launcher
        self.ui = ui
        self.tmp = Path(tmp)
        self.bin = self.tmp / "bin"
        self.cwd = self.tmp / "cwd"
        self.runtime = self.tmp / "run"
        for directory in (self.bin, self.cwd, self.tmp / "home"):
            directory.mkdir()
        self.runtime.mkdir(mode=0o700)
        self.notified = self.tmp / "notified"
        self.script("notify-send", f'printf "%s\\n" "$@" >> "{self.notified}"')
        self.script("fake-ui", "exit 0")
        self.outputs({"FAKE-1": LOGICAL})
        self.env = {
            "PATH": f"{self.bin}:/usr/bin:/bin",
            "HOME": str(self.tmp / "home"),
            "XDG_RUNTIME_DIR": str(self.runtime),
            "WAYLAND_DISPLAY": str(self.tmp / "no-such-display"),
        }

    def script(self, name, body):
        path = self.bin / name
        path.write_text(f"#!/bin/sh\n{body}\n")
        path.chmod(0o755)
        return path

    def outputs(self, logical, focused="FAKE-1"):
        (self.tmp / "outputs.json").write_text(json.dumps(
            {name: {"name": name, "logical": value} for name, value in logical.items()}))
        (self.tmp / "focused.json").write_text(json.dumps({"name": focused, "logical": logical[focused]}))
        self.script("niri", f'case "$3" in outputs) cat "{self.tmp}/outputs.json";; *) cat "{self.tmp}/focused.json";; esac')

    def compositor(self, width=1, height=1, stride=4, frames=None):
        path = self.tmp / "wayland"
        self.server = Compositor(path, frames or {"FAKE-1": (width, height, stride)})
        self.env["WAYLAND_DISPLAY"] = str(path)

    def config(self, text, name="config.ini"):
        path = self.tmp / name
        path.write_text(text)
        self.env["NIRICAPTURE_CONFIG"] = str(path)

    def start(self, *arguments, **environment):
        return subprocess.Popen([self.launcher, *arguments], env={**self.env, **environment}, cwd=self.cwd,
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)

    def notifications(self):
        return self.notified.read_text() if self.notified.exists() else ""

    def run(self, limit=None, timeout=20):
        # restore_signals=False keeps SIGXFSZ ignored, so a write past
        # RLIMIT_FSIZE fails with EFBIG like a full disk instead of killing.
        return subprocess.run([self.launcher, "--ui", str(self.bin / "fake-ui")], env=self.env, cwd=self.cwd,
                              capture_output=True, text=True, timeout=timeout, restore_signals=False,
                              preexec_fn=(lambda: resource.setrlimit(*limit)) if limit else None)


def captures(box):
    return list(box.runtime.glob("niricapture-*/capture-*"))


def test_success_keeps_shared_root(box):
    box.compositor()
    result = box.run()
    assert result.returncode == 0, result.stderr
    assert captures(box) == [], captures(box)
    # Another launcher may be between creating the root and its own directory.
    assert list(box.runtime.glob("niricapture-*")), "shared runtime root was removed"


def test_wrong_geometry_types(box):
    for key in ("x", "y", "width", "height", "scale"):
        for value in ("1", None, {}):
            box.outputs({"FAKE-1": dict(LOGICAL, **{key: value})})
            result = box.run()
            assert result.returncode == 1, (key, value, result.returncode, result.stderr)
            assert "niri logical output" in result.stderr, (key, value, result.stderr)


def test_disabled_output_is_not_a_monitor(box):
    box.outputs({"FAKE-1": LOGICAL, "eDP-1": None})
    result = box.run()
    assert "cannot connect to the Wayland display" in result.stderr, result.stderr


def test_overflowing_frame_geometry(box):
    # width * 4 wraps to 4 in 32 bits. The memory limit stops a 4 GiB copy.
    box.compositor(width=0x40000001, height=1, stride=4)
    result = box.run(limit=(resource.RLIMIT_AS, (1 << 30, 1 << 30)))
    assert result.returncode == 1, (result.returncode, result.stderr)
    assert "invalid screencopy buffer geometry" in result.stderr, result.stderr


def test_failed_session_write_leaves_nothing(box):
    box.compositor()
    result = box.run(limit=(resource.RLIMIT_FSIZE, (4, 4)))
    assert result.returncode == 1 and "session.json" in result.stderr, (result.returncode, result.stderr)
    assert captures(box) == [], captures(box)


def test_relative_xdg_directories_are_ignored(box):
    config = box.cwd / "cfg/niricapture/config.ini"
    config.parent.mkdir(parents=True)
    config.write_text("planted_key = 1\n")
    box.env["XDG_CONFIG_HOME"] = "cfg"
    result = box.run()
    assert "planted_key" not in result.stderr, result.stderr
    box.config("planted_key = 1\n")
    box.env["XDG_STATE_HOME"] = "state"
    result = box.run()
    assert "planted_key" in result.stderr, result.stderr
    assert not (box.cwd / "state").exists(), "log written below the working directory"


def test_unexpandable_save_dir(box):
    for value in ("$XDG_NO_SUCH_DIR/shots", "~nobody/shots"):
        box.config(f"save_dir = {value}\n")
        result = box.run()
        assert "save_dir" in result.stderr, (value, result.stderr)
    for value in ("$XDG_DATA_HOME/shots", "$XDG_DOWNLOAD_DIR", "~/shots", "/srv/shots"):
        box.config(f"save_dir = {value}\n")
        result = box.run()
        assert "save_dir" not in result.stderr, (value, result.stderr)


def test_log_is_bounded(box):
    log = box.tmp / "home/.local/state/niricapture/launcher.log"
    log.parent.mkdir(parents=True)
    log.write_text("old line\n" * 250000)
    box.config("planted_key = 1\n")
    box.run()
    text = log.read_text()
    assert "planted_key" in text, text[-300:]
    assert len(text) < 1024 * 1024, len(text)


def test_stuck_notification_is_killed(box):
    box.script("notify-send", "trap '' TERM\nexec sleep 14")
    box.config("planted_key = 1\n")
    start = time.monotonic()
    box.run()
    elapsed = time.monotonic() - start
    assert elapsed < 9, f"launcher exit took {elapsed:.1f} s"


def wait_for(condition, what, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = condition()
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {what}")


def child_of(process):
    text = Path(f"/proc/{process.pid}/task/{process.pid}/children").read_text().split()
    return int(text[0]) if text else None


def finish(process):
    if process.poll() is None:
        process.terminate()
    return process.communicate(timeout=15)[1]


def test_focused_output_of_several_is_captured(box):
    second = dict(LOGICAL, x=1920, width=64, height=48)
    box.outputs({"FAKE-1": LOGICAL, "FAKE-2": second}, focused="FAKE-2")
    box.compositor(frames={"FAKE-1": (1, 1, 4), "FAKE-2": (64, 48, 256)})
    box.script("fake-ui", f'cp "$2" "{box.tmp}/session.json"')
    result = box.run()
    assert result.returncode == 0, result.stderr
    monitors = json.loads((box.tmp / "session.json").read_text())["monitors"]
    assert [(m["name"], m["artifactWidth"], m["artifactHeight"]) for m in monitors] == [("FAKE-2", 64, 48)], monitors


def test_ui_captures_the_focused_of_two_screens(box):
    second = dict(LOGICAL, x=800, width=640, height=480)
    box.outputs({"FAKE-1": dict(LOGICAL, width=800, height=600), "FAKE-2": second}, focused="FAKE-2")
    box.compositor(frames={"FAKE-1": (800, 600, 3200), "FAKE-2": (640, 480, 2560)})
    screens = box.tmp / "screens.json"
    screens.write_text(json.dumps({"screens": [
        {"name": "FAKE-1", "x": 0, "y": 0, "width": 800, "height": 600},
        {"name": "FAKE-2", "x": 800, "y": 0, "width": 640, "height": 480}]}))
    box.config(f"save_dir = {box.tmp}/shots\nfilename_template = shot.png\nclipboard = false\n"
               "show_thumbnail = false\nscreenshot_notification = false\n")
    quick = box.script("quick-ui", f'exec "{box.ui}" "$@" --quick')
    process = box.start("--mode", "fullscreen", "--ui", str(quick), QT_QPA_PLATFORM=f"offscreen:configfile={screens}")
    stderr = process.communicate(timeout=20)[1]
    assert process.returncode == 0, stderr
    header = (box.tmp / "shots/shot.png").read_bytes()[:24]
    assert struct.unpack(">II", header[16:24]) == (640, 480), header


def test_responsive_ui_outlives_the_deadline(box):
    box.compositor()
    process = box.start("--ui", box.ui, QT_QPA_PLATFORM="offscreen", NIRICAPTURE_UI_WAIT_TIMEOUT_MS="2500")
    try:
        time.sleep(6)
        assert process.poll() is None, "a responsive UI was stopped: " + process.communicate()[1]
        # A frozen UI must still be stopped: 2.5 s of silence and 5 s of grace.
        os.kill(child_of(process), signal.SIGSTOP)
        stderr = process.communicate(timeout=12)[1]
        assert process.returncode == 1 and "stopped responding" in stderr, (process.returncode, stderr)
        assert "stopped responding" in box.notifications(), box.notifications()
    finally:
        finish(process)


def test_second_launch_leaves_the_first_alone(box):
    box.compositor()
    box.script("fake-ui", "exec sleep 30")
    first = box.start("--ui", str(box.bin / "fake-ui"))
    try:
        wait_for(lambda: captures(box), "the first capture")
        second = box.run()
        assert second.returncode == 1 and "already" in second.stderr, (second.returncode, second.stderr)
        assert len(captures(box)) == 1 and first.poll() is None, captures(box)
        assert box.notifications() == "", box.notifications()
    finally:
        finish(first)
    box.script("fake-ui", "exit 0")
    result = box.run()
    assert result.returncode == 0, result.stderr


def test_lock_is_free_after_sigkill(box):
    box.compositor()
    box.script("fake-ui", "exec sleep 30")
    first = box.start("--ui", str(box.bin / "fake-ui"))
    wait_for(lambda: captures(box), "the first capture")
    first.kill()
    first.communicate(timeout=5)
    box.script("fake-ui", "exit 0")
    result = box.run()
    assert result.returncode == 0, result.stderr


def test_fatal_errors_are_notified(box):
    result = box.run()
    assert result.returncode == 1, result.stderr
    assert "cannot connect to the Wayland display" in box.notifications(), box.notifications()
    box.notified.unlink()
    box.compositor()
    box.script("fake-ui", "exit 3")
    assert box.run().returncode == 1
    assert "UI" in box.notifications(), box.notifications()
    box.notified.unlink()
    box.script("fake-ui", "exit 0")
    assert box.run().returncode == 0
    assert box.notifications() == "", box.notifications()


def main():
    launcher = str(Path(sys.argv[1]).resolve())
    ui = str(Path(sys.argv[2]).resolve())
    failures = 0
    for name, test in sorted(globals().items()):
        if not name.startswith("test_"):
            continue
        with tempfile.TemporaryDirectory(prefix="launcher-robust-") as tmp:
            try:
                test(Sandbox(launcher, ui, tmp))
                print(f"PASS {name}")
            except (AssertionError, OSError, subprocess.TimeoutExpired) as error:
                failures += 1
                print(f"FAIL {name}: {str(error)[:600]}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
