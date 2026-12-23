#!/usr/bin/env python3
"""Launcher failure paths, without a real niri or Wayland session.

A fake `niri` answers the output queries and a minimal fake compositor speaks
just enough of the Wayland wire protocol to serve one screencopy frame.
"""

import json
import os
from pathlib import Path
import resource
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
    """Serves wl_shm, one wl_output named FAKE-1 and zwlr_screencopy_manager_v1."""

    GLOBALS = {1: ("wl_shm", 1), 2: ("wl_output", 4), 3: ("zwlr_screencopy_manager_v1", 3)}

    def __init__(self, path, width, height, stride):
        self.frame = (width, height, stride)
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(str(path))
        self.server.listen(1)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def send(self, target, opcode, payload=b""):
        self.client.sendall(struct.pack("<II", target, (len(payload) + 8) << 16 | opcode) + payload)

    def serve(self):
        try:
            self.client, _ = self.server.accept()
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
                for name, (interface, version) in self.GLOBALS.items():
                    self.send(new_id, 0, struct.pack("<I", name) + string(interface) + struct.pack("<I", version))
        elif kind == "wl_registry":
            name, = struct.unpack_from("<I", body)
            new_id, = struct.unpack("<I", body[-4:])
            self.objects[new_id] = self.GLOBALS[name][0]
            if self.objects[new_id] == "wl_output":
                self.send(new_id, 4, string("FAKE-1"))
                self.send(new_id, 2)
        elif kind == "zwlr_screencopy_manager_v1" and opcode == 0:
            new_id, = struct.unpack_from("<I", body)
            self.objects[new_id] = "frame"
            self.send(new_id, 0, struct.pack("<IIII", 1, *self.frame))
            self.send(new_id, 6)
        elif kind == "frame" and opcode == 0:
            self.send(target, 1, struct.pack("<I", 0))
            self.send(target, 2, struct.pack("<III", 0, 0, 0))


class Sandbox:
    def __init__(self, launcher, tmp):
        self.launcher = launcher
        self.tmp = Path(tmp)
        self.bin = self.tmp / "bin"
        self.cwd = self.tmp / "cwd"
        self.runtime = self.tmp / "run"
        for directory in (self.bin, self.cwd, self.tmp / "home"):
            directory.mkdir()
        self.runtime.mkdir(mode=0o700)
        self.script("notify-send", "exit 0")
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

    def compositor(self, width=1, height=1, stride=4):
        path = self.tmp / "wayland"
        self.server = Compositor(path, width, height, stride)
        self.env["WAYLAND_DISPLAY"] = str(path)

    def config(self, text, name="config.ini"):
        path = self.tmp / name
        path.write_text(text)
        self.env["NIRICAPTURE_CONFIG"] = str(path)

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
    box.outputs({"FAKE-1": LOGICAL, "eDP-1": LOGICAL})
    result = box.run()
    assert result.returncode == 1 and "single monitor only" in result.stderr, result.stderr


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


def main():
    launcher = str(Path(sys.argv[1]).resolve())
    failures = 0
    for name, test in sorted(globals().items()):
        if not name.startswith("test_"):
            continue
        with tempfile.TemporaryDirectory(prefix="launcher-robust-") as tmp:
            try:
                test(Sandbox(launcher, tmp))
                print(f"PASS {name}")
            except (AssertionError, subprocess.TimeoutExpired) as error:
                failures += 1
                print(f"FAIL {name}: {str(error)[:600]}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
