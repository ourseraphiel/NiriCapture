#!/usr/bin/env python3
"""Exercise launcher OCR configuration, session privacy, and cleanup.

Requires a real niri + Wayland session (the launcher captures the focused output
before spawning the UI); exits 77 (skip) otherwise. The fake UI records the
private session JSON, its mode, and its path, then exits.
"""

import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

FAKE_UI = """#!/usr/bin/env python3
import json, os, stat, sys
from pathlib import Path
args = sys.argv[1:]
session = Path(args[args.index("--session-json-file") + 1])
result = {
    "mode": stat.S_IMODE(session.stat().st_mode),
    "json": json.loads(session.read_text()),
    "sessionPath": str(session),
    "sessionDir": str(session.parent),
    "entries": sorted(os.listdir(session.parent)),
}
with open(os.environ["FAKE_UI_RESULT"], "w") as handle:
    json.dump(result, handle)
"""

FAKE_NOTIFY = """#!/usr/bin/env python3
import os, sys
with open(os.environ["FAKE_NOTIFY_RESULT"], "w") as handle:
    handle.write("\\n".join(sys.argv[1:]))
"""

SECRET = "NIRI_OCR_SECRET_4b7e9c1a"
REJECTED_URL_SECRET = "NIRI_OCR_URL_SECRET_7c1d9e42"
REJECTED_KEY_SECRET = "NIRI_OCR_KEY_SECRET_6f2d8a3b"


def base_config():
    return (
        "save = false\n"
        "clipboard = false\n"
        "show_thumbnail = false\n"
        "screenshot_notification = false\n"
    )


def run_launcher(launcher, tmp, config_bytes):
    config = tmp / "config.ini"
    config.write_bytes(config_bytes)
    state = tmp / "state"
    notify_capture = tmp / "notify.txt"
    result_path = tmp / "result.json"
    bindir = tmp / "bin"
    bindir.mkdir(exist_ok=True)
    notify = bindir / "notify-send"
    notify.write_text(FAKE_NOTIFY)
    notify.chmod(0o755)
    fake_ui = tmp / "fake-ui.py"
    fake_ui.write_text(FAKE_UI)
    fake_ui.chmod(0o755)
    env = dict(os.environ)
    env.update({
        "NIRICAPTURE_CONFIG": str(config),
        "XDG_STATE_HOME": str(state),
        "FAKE_UI_RESULT": str(result_path),
        "FAKE_NOTIFY_RESULT": str(notify_capture),
        "PATH": str(bindir) + os.pathsep + env.get("PATH", ""),
    })
    env.pop("NIRICAPTURE_UI_WAIT_TIMEOUT_MS", None)
    proc = subprocess.run(
        [launcher, "--ui", str(fake_ui)],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=30,
    )
    data = json.loads(result_path.read_text()) if result_path.exists() else None
    log = state / "niricapture" / "launcher.log"
    log_text = log.read_text(errors="replace") if log.exists() else ""
    notify_text = notify_capture.read_text(errors="replace") if notify_capture.exists() else ""
    return proc, data, log_text, notify_text, log


def check_session_privacy(data):
    assert data is not None, "fake UI did not record the session"
    assert data["mode"] == 0o600, ("session mode", oct(data["mode"]))
    assert data["sessionPath"].endswith("/session.json"), data["sessionPath"]
    assert data["entries"] == ["frame.rgba", "session.json"], data["entries"]
    assert not Path(data["sessionPath"]).exists(), "session.json left after exit"
    assert not Path(data["sessionDir"]).exists(), "session directory left after exit"


def test_defaults(launcher, tmp):
    proc, data, log_text, notify_text, log = run_launcher(launcher, tmp, base_config().encode())
    assert proc.returncode == 0, (proc.returncode, proc.stderr)
    defaults = data["json"]["defaults"]
    assert defaults["ocrMode"] == "off", defaults["ocrMode"]
    assert defaults["ocrEngine"] == "tesseract", defaults["ocrEngine"]
    assert defaults["ocrLanguages"] == "eng+chi_sim", defaults["ocrLanguages"]
    assert defaults["ocrCommand"] == "", defaults["ocrCommand"]
    assert defaults["ocrOutput"] == "text", defaults["ocrOutput"]
    assert defaults["ocrTimeout"] == 30, defaults["ocrTimeout"]
    assert defaults["ocrApiUrl"] == "", defaults["ocrApiUrl"]
    assert defaults["ocrApiKey"] == "", defaults["ocrApiKey"]
    assert not log.exists() and log_text == "" and notify_text == "", (log_text, notify_text)
    assert "unknown key" not in proc.stderr and "warning" not in proc.stderr.lower(), proc.stderr
    check_session_privacy(data)
    print("PASS launcher OCR defaults remain off")


def test_valid_ocr_keys(launcher, tmp):
    stub = Path.home() / "niricapture-ocr-stub.sh"
    config = base_config() + (
        "ocr_mode = capture\n"
        "ocr_engine = command\n"
        "ocr_languages = eng+chi_sim\n"
        f"ocr_command = {stub} {{image}}\n"
        "ocr_output = json\n"
        "ocr_timeout = 17\n"
        "ocr_api_url = https://ocr.example.invalid/paddle\n"
        f"ocr_api_key = {SECRET}\n"
    )
    proc, data, log_text, notify_text, log = run_launcher(launcher, tmp, config.encode())
    assert proc.returncode == 0, (proc.returncode, proc.stderr)
    defaults = data["json"]["defaults"]
    expected = {
        "ocrMode": "capture",
        "ocrEngine": "command",
        "ocrLanguages": "eng+chi_sim",
        "ocrCommand": f"{stub} {{image}}",
        "ocrOutput": "json",
        "ocrTimeout": 17,
        "ocrApiUrl": "https://ocr.example.invalid/paddle",
        "ocrApiKey": SECRET,
    }
    for key, value in expected.items():
        assert defaults[key] == value, (key, defaults[key], value)
    assert SECRET not in proc.stdout and SECRET not in proc.stderr, proc.stderr
    assert log_text == "" and notify_text == "", (log_text, notify_text)
    assert log_text.find(SECRET) == -1, log_text
    check_session_privacy(data)
    print("PASS launcher OCR keys reach private session JSON")


def test_invalid_values_keep_previous(launcher, tmp):
    stub = Path.home() / "niricapture-ocr-stub.sh"
    config = base_config().encode() + (
        "ocr_mode = capture\n"
        "ocr_mode = bogus\n"
        "ocr_engine = command\n"
        "ocr_engine = bogus\n"
        "ocr_languages = eng+chi_sim\n"
        "ocr_languages =\n"
        f"ocr_command = {stub} {{image}}\n"
        f"ocr_command = {stub}.replacement\0ignored\n"
        "ocr_output = json\n"
        "ocr_output = bogus\n"
        "ocr_timeout = 17\n"
        "ocr_timeout = 0\n"
        "ocr_timeout = abc\n"
        "ocr_api_url = https://ocr.example.invalid/valid\n"
        f"ocr_api_url = bad\r{REJECTED_URL_SECRET}\n"
        f"ocr_api_key = {SECRET}\n"
        f"ocr_api_key = bad\r{REJECTED_KEY_SECRET}\n"
    ).encode()
    proc, data, log_text, notify_text, log = run_launcher(launcher, tmp, config)
    assert proc.returncode == 0, (proc.returncode, proc.stderr)
    defaults = data["json"]["defaults"]
    expected = {
        "ocrMode": "capture",
        "ocrEngine": "command",
        "ocrLanguages": "eng+chi_sim",
        "ocrCommand": f"{stub} {{image}}",
        "ocrOutput": "json",
        "ocrTimeout": 17,
        "ocrApiUrl": "https://ocr.example.invalid/valid",
        "ocrApiKey": SECRET,
    }
    for key, value in expected.items():
        assert defaults[key] == value, (key, defaults[key], value)

    stderr = proc.stderr
    for key in ("ocr_mode", "ocr_engine", "ocr_languages", "ocr_output", "ocr_timeout", "ocr_api_url", "ocr_api_key"):
        assert f"{key}:" in stderr, (key, stderr)
    # The NUL-containing ocr_command line is rejected by the line parser
    # without echoing the value; the other eight invalid sets (mode, engine,
    # languages, output, timeout twice, api_url, api_key) fail validation and
    # keep their previous values.
    assert stderr.count("keeping previous value") == 8, stderr
    assert stderr.count("line contains NUL; line ignored") == 1, stderr
    assert log.exists(), "launcher.log missing for warnings"
    assert stat.S_IMODE(log.stat().st_mode) == 0o600, oct(stat.S_IMODE(log.stat().st_mode))
    assert log_text.count("keeping previous value") == 8, log_text
    assert log_text.count("line contains NUL; line ignored") == 1, log_text
    assert "NiriCapture config warning" in notify_text, notify_text
    assert notify_text.strip(), "notification not sent"
    for secret in (SECRET, REJECTED_URL_SECRET, REJECTED_KEY_SECRET):
        assert secret not in proc.stdout, "secret on stdout"
        assert secret not in stderr, "secret in stderr"
        assert secret not in log_text, "secret in launcher.log"
        assert secret not in notify_text, "secret in notification"
    check_session_privacy(data)
    print("PASS launcher OCR invalid values keep previous and redact API key")


def main():
    if (not os.environ.get("WAYLAND_DISPLAY") or not os.environ.get("XDG_RUNTIME_DIR") or
            shutil.which("niri") is None):
        print("SKIP: needs a running niri/Wayland session")
        return 77
    launcher = str(Path(sys.argv[1]).resolve())
    for test in (test_defaults, test_valid_ocr_keys, test_invalid_values_keep_previous):
        with tempfile.TemporaryDirectory(prefix="launcher-config-") as tmp:
            test(launcher, Path(tmp))
    print("PASS all launcher OCR config cases")
    return 0


if __name__ == "__main__":
    sys.exit(main())
