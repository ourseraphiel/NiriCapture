# NiriCapture Codebase Audit

> Note (2026-12-21): the stale Hyprland documents, `tools/hdr-latency/` and unused headers that some findings mention were removed, and this file moved from the repository root to `docs/audit.md`.

- **Date:** 2026-12-14
- **Tree audited:** branch `niri-port` at `70e7ef4` (includes the upstream/master merge)
- **Type:** Read-only review. No source code was modified for this audit; this report is the only file added.

---

## Project Overview

NiriCapture is a fork of HyprCapture (originally a Hyprland plugin) adapted to the
niri Wayland compositor. The Hyprland plugin and all Hyprland-only features
(window capture, recording, HDR output, scrolling capture, `hyprcapture-shot`)
were stripped in stages A–F; what remains is a two-binary tool plus an OCR helper:

| Component | Entry point | Role |
|---|---|---|
| `niricapture-launch` | `src/launcher/main.cpp` | Queries niri (`niri msg --json outputs/focused-output`), freezes the focused output with `zwlr_screencopy` into a memfd-backed wl_shm buffer, converts to RGBA, writes a private session directory (`frame.rgba` + `session.json`) under `$XDG_RUNTIME_DIR/hyprcapture-<uid>/capture-XXXXXX`, then spawns the UI and waits for it. Also parses `~/.config/niricapture/config.ini`. |
| `hyprcapture-ui` | `src/ui/main.cpp` | Qt 6 / LayerShellQt overlay: fullscreen/region selection over the frozen frame (`capture_overlay.cpp`), annotation editor (`annotation_editor.cpp`), live-text OCR layer, pinning, watermarks, clipboard (`wl-copy` via trusted-path resolution with a Qt fallback), result thumbnail (xdg portal/DBus), notifications (`notify-send` via trusted path). |
| `hyprcapture-ocr` | `src/ocr/main.cpp`, `src/shared/ocr_*.cpp` | Standalone OCR probe/CLI: external engines (Tesseract, PaddleOCR CLI/HTTP API, custom commands) run as supervised child processes; results parsed defensively and refined against image ink (`ocr_refine.cpp`). |
| Shared layer | `src/shared/` | `config` (defaults, filename/notification templates, XDG user-dirs), `protocol` (bounded session JSON encode/decode between launcher and UI), `trusted_path` (owner/mode/parent-chain validation before executing helpers), `process_environment` (child-env allowlist), `supervised_process` (process-group supervision for OCR children). |

Execution flow for a capture: keybind → `niricapture-launch --mode region|fullscreen [--editor]`
→ screencopy freeze → private session dir → `hyprcapture-ui --session-json-file …`
→ user selects region (or confirms/toggles editor) → PNG written `0600` with `NewOnly`
semantics to the save dir, copied to clipboard, thumbnail/notification shown →
launcher reaps the UI, deletes the session dir, exits.

Build: CMake ≥3.19, C++23, Qt 6.12, LayerShellQt, nlohmann-json, GLib/GIO,
ICU + OpenSSL (OCR), wayland-client + wayland-scanner (launcher only).
Tests: 34 CTest entries (`tests/`, offscreen Qt), including bwrap-sandboxed OCR suites.

---

## Audit Plan

1. **Map the architecture** from CMakeLists, source layout, README, and `docs/todo.md`
   (already done in Overview). Verify how capture is triggered, frozen, transferred
   (private files, not IPC), selected, saved, copied, and cleaned up.
2. **Review by subsystem**, reading the actual code (not docs):
   - Launcher + session protocol + config parsing (`src/launcher`, `src/shared/protocol|config`).
   - Output paths: save/clipboard/thumbnail/notification/watermark and the
     trusted-execution helpers (`trusted_path`, `process_environment`, `supervised_process`).
   - Overlay/editor/pin/Live-Text and the OCR engine/API/parser.
3. **Cross-cutting checks:** subprocess invocation and trust, timeouts and reaping,
   file creation modes/atomicity/cleanup, geometry/integer bounds on
   compositor- and parser-supplied data, environment/path handling, dead code,
   stale documentation, build-flag hygiene, CI coverage.
4. **Validation:** fresh configure + full build with the project's `-Wall -Wextra`
   flags, full `ctest` run, and inspection of the three pre-existing failing
   subtests to classify them. No live-session or destructive testing was performed.
5. **Report only code-backed issues.** Anything not provable from the code is
   marked *Potential* with its precondition stated.

---

## Findings

Severity scale: Critical / High / Medium / Low. Status: **Confirmed** (provable
from the code as written) or **Potential** (requires a stated precondition).

### F01 — Failed save can leave an invisible, trapped overlay

- **Severity:** High
- **Status:** Confirmed — **reproduced live 2026-12-14, fixed in `a4799af`**
  (see addendum at the end of this finding)
- **Location:** `src/ui/capture_overlay.cpp:1012-1022, 2340-2343, 2432-2441, 2504-2513`
- **Problem:** On the non-edited path, `renderAndSaveCapture()` starts the fade-out
  *before* the asynchronous save. If the save then fails (disk full, AV-quarantined
  folder, unwritable path), the failure callback re-shows the overlay but never
  resets the fade state. The overlay is shown at opacity 0 — invisible — and a
  subsequent Escape/Cancel does nothing, because `fadeOutThen()` early-returns and
  its `qApp->quit()` callback is never registered. The user is left with a
  fullscreen invisible surface that must be killed from another terminal.
- **Evidence:**
  - `fadeOutThen()` sets `m_fadeOutStarted = true` and fades `overlayOpacity` to `0.0`
    (`capture_overlay.cpp:1013-1015`).
  - Non-edited renders call `fadeOutThen({})` before `saveImage()` (`:2340-2343`).
  - The failure branch sets `m_finishing = false`, calls `overlay->show()`, records the
    error and returns — no opacity or `m_fadeOutStarted` reset (`:2432-2441`).
  - `m_fadeOutStarted` has exactly one assignment (`= true`, `:1015`) and is never reset
    anywhere in the file; `setOverlayOpacity` is not called on this path.
  - `cancelCapture()` depends on `fadeOutThen([this]{ qApp->quit(); })` (`:2504-2513`),
    which returns immediately once `m_fadeOutStarted` is true.
  - Trigger is realistic: `savePng()` fails on any unwritable/full save directory
    (`src/ui/capture_output.cpp:12-29`).
- **Suggested fix:** In the save-failure branch, reset `m_fadeOutStarted = false` and
  `setOverlayOpacity(1.0)` before `show()`. Longer term, start the fade only after the
  save attempt succeeds, or make `cancelCapture()` quit directly when a fade is
  already in flight.
- **Addendum (2026-12-14):** Reproduced in the real niri session with a read-only
  test `save_dir` (via `NIRICAPTURE_CONFIG`, launcher under `timeout`): after the
  failed save the overlay was entirely gone (normal desktop, `Overlay layer: (empty)`)
  while launcher+UI kept running; Escape did nothing; the UI had to be SIGTERMed
  manually (`~/niricapture-evidence/f01-repro-*.png`). Live behavior was slightly
  worse than the code-only analysis: the still-running fade's completion `hide()`
  also races the failure branch's `show()`. Fixed in `a4799af`: the failure branch
  stops any running fade animation, clears `m_fadeOutStarted`, and restores full
  opacity before showing. Verified live (overlay visible with the save error,
  Escape exits 0, layers empty) and by regression test
  `failedSaveRestoresOverlayAfterFade` (fails without the fix).

### F02 — Escape in a text annotation commits the edit instead of cancelling it

- **Severity:** Medium
- **Status:** Confirmed — **fixed in `29dda38`** (see addendum at the end of this finding)
- **Location:** `src/ui/annotation_editor.cpp:388-395, 413-419, 1468-1472, 2176-2185`
- **Problem:** The editor carefully distinguishes accept/cancel for text editing
  (Escape → `finished(false)`, Ctrl+Enter → `finished(true)`), but the stored finish
  lambda discards the flag and always saves. Pressing Escape while typing commits
  the text: a new annotation is added, or an existing one is replaced with the
  edited text instead of being restored.
- **Evidence:**
  - `AnnotationTextInput` calls `finished(false)` on Escape (`:388-390`); `TextBoxFrame`
    forwards `accept` (`:413-419`); `finishTextEditing(bool accept)` forwards it (`:1468-1472`).
  - But the lambda is `[this, …](bool) { … saveText(true); … }` — unnamed parameter,
    unconditional save (`:2176-2178`).
- **Suggested fix:** Name the parameter and branch: accept → `saveText(true)`;
  cancel → restore the pre-edit text (or discard a new draft) instead of saving.
- **Addendum (2026-12-14):** Fixed in `29dda38`. `finishText` now forwards a cancel
  as `completeText(nullopt, final)`: the new-text callback drops the live preview
  pushed while typing, and the edit-existing callback restores the pre-edit
  annotation; neither commits. Ctrl+Enter/click-outside still accept. Verified by
  new test `textEscapeCancelsNewAndEditedText` (fails without the fix), the updated
  `textAutosavesAndOutsideClickFinishes` expectation, and live editor sessions
  (typed text + Escape → absent from saved PNG; typed text + Ctrl+Enter → present;
  evidence `~/niricapture-evidence/f02-*.png`). Note: that test's trailing
  canvas-Escape→`cancelRequested` assert now clicks the Cancel button because
  offscreen focus would not restore reliably for the shortcut; the shortcut path
  itself was exercised live.

### F03 — Launcher has no signal handling and no timeout waiting for the UI

- **Severity:** Medium
- **Status:** Confirmed — **reproduced live 2026-12-14, fixed in `fdfcfa7`** (see addenda)
- **Location:** was `src/launcher/main.cpp:1245-1261`; now `waitForUiProcess`/`installUiSignalHandlers` at `:1074-1160`, spawn/wait wiring at `:1355-1410`
- **Problem:** The launcher installs no `SIGINT`/`SIGTERM` handler and does not
  forward termination to the UI child. If only the launcher is terminated (e.g.
  `timeout`, `systemctl --user stop`, a stray `kill`), it dies without
  `cleanupSession()`, the UI continues as an orphan holding the layer surface, and
  the private session directory (frozen frame + session JSON) is left behind until
  tmpfs cleanup. A hung UI likewise blocks the unbounded `waitpid` forever.
- **Evidence:** The only signal use in the file is sending `SIGTERM` to a
  notification child (`:718`). The wait loop (`:1246-1252`) retries `EINTR` but has
  no deadline and no forwarding logic; cleanup runs only after normal child exit (`:1259`).
- **Suggested fix:** Install a handler (or `signalfd`) that forwards SIGTERM/SIGINT to
  the child process group, waits briefly, then cleans up. Optionally bound the wait.
- **Addendum — live reproduction (2026-12-14, real niri session, `timeout`-wrapped
  launches, overlay up in region mode):**
  - *SIGTERM to launcher only:* launcher dies; UI survives reparented to the user
    systemd instance (ppid 919) with the overlay surface still mapped and
    `Keyboard interactivity: exclusive` (`niri msg layers`); had to be killed
    manually. The per-session capture directory was *not* left behind in this
    scenario — the UI deletes `frame.rgba`/`session.json` at load
    (`src/ui/capture_overlay.cpp:740`, `src/ui/main.cpp:435-436`) — but the shared
    runtime root and thumbnail-preview PNGs remain (by design).
  - *SIGINT to launcher only:* with default disposition restored (as in a terminal
    foreground launch), same orphaning. As inherited from a non-interactive shell
    background job, SIGINT is instead *ignored* entirely (launcher cannot be
    Ctrl-C'd) — also undesirable.
  - *SIGHUP to launcher only:* same orphaning. *Process-group SIGHUP* (setsid
    approximation of terminal close): both launcher and UI die (UI takes the
    default HUP action), no orphan, layers empty; a real terminal close also
    revokes the controlling tty, which was not simulated.
  - *Hung UI:* `SIGSTOP` on the UI leaves the launcher blocked in `wait4`
    (`/proc/<pid>/wchan`, `ps` STAT `S<`) indefinitely — observed 12 s with the
    overlay still mapped; the wait at `:1246` has no deadline. `SIGCONT` + Escape
    afterwards exited cleanly (code 0).
- **Addendum — fix (2026-12-14, `fdfcfa7`):** Self-pipe handlers forward
  SIGTERM/SIGINT/SIGHUP to the UI child (5 s grace, then SIGKILL), cleanup runs,
  launcher exits 128+signo. The UI child is fork/exec'd with
  `PR_SET_PDEATHSIG` (SIGTERM) + reparent check, so it dies even on launcher
  SIGKILL. The UI wait is bounded at 10 min by default (generous for an
  interactive UI; override `NIRICAPTURE_UI_WAIT_TIMEOUT_MS`, documented in
  `examples/config.ini`), then SIGTERM/grace/SIGKILL and exit 1. Verified live:
  TERM→143, INT→130, HUP→129, KILL→137 (PDEATHSIG), no orphan UI, layers empty;
  SIGSTOPped UI with 2000 ms env deadline ended launcher in 6823 ms (≈2000+5000
  grace); normal drag-save/Escape flows unchanged (exit 0). New
  `launcher-signals` ctest integration test covers all five cases with a fake
  UI (fails against the pre-fix launcher).

### F04 — Screencopy timeout is per-poll, not an overall deadline

- **Severity:** Medium
- **Status:** Confirmed logic; **behavior Potential** (not reproduced — needs a
  compositor that keeps sending non-terminal events; **fixed in `6b56557`**)
- **Location:** `src/launcher/main.cpp:266-287` (`kCaptureTimeoutMs = 5000`, `:46`)
- **Problem:** Each loop iteration polls for another 5 s. Any dispatched event — or
  `EINTR` — resets the budget. A compositor that keeps sending events which are
  neither `ready` nor `failed` (e.g. repeated damage) keeps the launcher in the loop
  indefinitely with the output frozen.
- **Evidence:** `while (!ready && !failed && error.empty()) { poll(…, kCaptureTimeoutMs); … }`
  with no cumulative `steady_clock` deadline (`:266-287`).
- **Suggested fix:** Compute a single deadline before the loop and pass the remaining
  time to each `poll()`.
- **Addendum (2026-12-14):** Re-verified in code at `src/launcher/main.cpp:46,266-287`:
  `poll(..., kCaptureTimeoutMs)` (5000 ms) per iteration at `:272`, `EINTR` continues
  the loop (`:278-279`), any successful dispatch loops back to a fresh poll. No
  `steady_clock` deadline exists in `captureFrame` (the only one in the file is the
  notification wait at `:709`). Not reproduced live: niri completes screencopy
  promptly, and safely simulating an event-spamming compositor in the real session
  was judged out of scope. Remains Potential as a behavior, Confirmed as code logic.
- **Addendum — fix (2026-12-14, `6b56557`):** One `steady_clock` deadline for the
  whole `captureFrame` wait (same 5 s budget, `src/launcher/main.cpp:269-277`);
  each poll gets only the remaining time. Verified live: normal region captures
  unchanged (3× 601×401 saves, exit 0, no timing change); ctest at baseline.
  The event-spam scenario remains unreproduced (Potential), so this is a
  logic-level fix without a behavioral regression test.

### F05 — `runProcess()` (`niri msg`) can hang forever, buffers unbounded output, mishandles `EINTR`

- **Severity:** Medium
- **Status:** Confirmed; fixed 2026-12-21 (test `launcher-niri-query`)
- **Location:** `src/launcher/main.cpp:316-355, 387-403`
- **Problem:** The helper used for `niri msg --json outputs` and `focused-output`
  blocks reading stdout with no deadline and no size cap; a hung `niri` blocks the
  launcher before capture, and a chatty/broken `niri` can grow memory without bound.
  A `read()` error (including `EINTR` from a signal) exits the loop silently and the
  failure is misattributed to the child; `waitpid()` is attempted exactly once, so
  an `EINTR` there loses the exit status and leaks the zombie.
- **Evidence:** `while ((count = read(...)) > 0) output.append(...)` (`:344-345`);
  single `waitpid` with no retry (`:348-351`).
- **Suggested fix:** Add a deadline (poll-based read), a byte cap (the JSON is small),
  `EINTR` retries for both `read()` and `waitpid()`, and reap before returning errors.

### F06 — Screencopy geometry is validated with overflowing arithmetic and no upper bound before allocation

- **Severity:** Medium
- **Status:** Confirmed code path; exploitation requires a buggy/malicious compositor; **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:152-179, 298-314, 1197-1206`; cf. protocol limits in `src/shared/protocol.cpp:38-40`
- **Problem:** `state.width * 4` wraps modulo 2³² for widths ≥ 2³⁰, and there is no
  check against the protocol's own 32768-dimension limit (or `INT32_MAX`) before
  `memfd_create`/`mmap`/conversion. Sizes are then narrowed to `int32_t` for the
  Wayland pool/buffer requests. A bogus compositor frame can cause truncated
  requests, huge allocations, or an uncaught `bad_alloc` from the conversion vector.
  The session is only rejected at the protocol layer *after* capture and conversion.
- **Evidence:** `if (… state.stride < state.width * 4)` (`:152`);
  `state.size = stride * height` → `mmap` (`:157-167`); `static_cast<int32_t>(state.size)` (`:172-179`);
  `std::vector<uint8_t> rgba(width * height * 4)` (`:299`).
- **Suggested fix:** Validate `width`/`height` against 32768 (and `stride*height`
  against `INT32_MAX`/a byte cap) in `createShmBuffer()` before any allocation,
  using 64-bit arithmetic.
- **Addendum (2026-12-23):** Reproduced with a fake compositor: a wrapping width aborted the launcher with `bad_alloc`. Dimensions are now limited to 32768 and the buffer to `INT32_MAX` before any allocation. Test: `launcher-robustness`.

### F07 — UI silently falls back when the session file cannot be loaded, and deletes it anyway

- **Severity:** Medium
- **Status:** Confirmed fallthrough; downstream effect Potential; fixed 2026-12-21 (test `session-file`)
- **Location:** `src/ui/main.cpp:428-441`
- **Problem:** If the private-runtime check or `open()` fails, `sessionJson` keeps the
  `--session-json` value (default `"{}"`) with no warning and no nonzero exit; the
  file is then removed regardless. The user gets an overlay without the frozen frame
  (or a confusing failure) instead of a diagnosable error. There is also no
  `file.size()` recheck after opening (the thumbnail-save branch at `:369` has one),
  so a file grown between check and `readAll()` can exceed the intended limit before
  the decoder's 8 MiB check applies.
- **Evidence:** `loaded` gates only the assignment (`:432-434`); removal is
  unconditional for private paths (`:435-436`); overlay is constructed with the
  fallback JSON (`:441`).
- **Suggested fix:** Warn and exit nonzero when a `--session-json-file` was given but
  could not be loaded; recheck size after open (or read with a cap).

### F08 — Planned save path can lose the capture to a same-name collision instead of retrying

- **Severity:** Medium
- **Status:** Confirmed — **race reproduced live 2026-12-14, fixed in `e0a0abb`** (see addenda)
- **Location:** `src/ui/capture_output.cpp:32-49, 67-74, 99-102, 105-120`
- **Problem:** `uniqueOutputPath()` *checks* for existence, but the file is created
  later with `NewOnly`. Anything that creates that predictable timestamped name in
  between (a second capture in the same second, another tool, a pre-planted file)
  makes `savePng()` fail and the whole capture is reported lost with a generic error
  instead of trying the next suffix. `dir.mkpath(".")` failure is likewise unchecked
  and surfaces as the same generic error.
- **Evidence:** existence loop at `:41-46`; `WriteOnly|NewOnly` open at `:14`;
  abort-without-retry at `:67-74`; same plan-then-write shape in `CaptureSave::save()` (`:112-113`).
- **Suggested fix:** Retry `uniqueOutputPath`-style selection inside the save loop
  when `NewOnly` fails with `EEXIST` (a few attempts), and check/report `mkpath` errors.
- **Addendum — live reproduction (2026-12-14, test config via `NIRICAPTURE_CONFIG`):**
  - *Collision existing at planning time* is handled: pre-created `collide.png`
    kept its contents; the capture saved as `collide-1.png` (601×401, exit 0).
  - *Race between planning and writing* reproduced deterministically with an
    inotify watcher that creates the planned target name the moment the
    thumbnail-preview appears (after planning, before the worker opens the file):
    racer file survived byte-for-byte, **no `collide-1.png` was created — the
    capture was lost** (not overwritten, not retried). The user sees the restored
    overlay with "Could not save the image. Check the output directory and try
    again." and can only recover by pressing Capture again (which replans).
    Evidence: `~/niricapture-evidence/ph1-collision-race*.png/.txt`.
- **Addendum — fix (2026-12-14, `e0a0abb`):** `writeCaptureOutput` retries the next
  `-N` suffix (bounded, 100 attempts) when publishing reports a collision, keeping
  existing suffix/timestamp planning; the overlay completion check now treats a
  retried save as success. Verified live: the Phase-1 inotify race now saves
  `collide-1.png` (601×401, launcher exit 0) with the racer file byte-identical;
  unit test covers `-1`/`-2` retries with no temp leftovers. The result
  thumbnail was initially launched before the save with the *planned* target
  path, so after a mid-save retry its Delete/Open target could name the racing
  file; fixed by launching it only after the save completes, with the published
  path (verified live by deleting from the thumbnail after the race: the saved
  `collide-1.png` was removed and the racer's `collide.png` stayed intact).
  Normal (no-race) thumbnail/clipboard/notification flows verified live.

### F09 — Output writes are non-atomic and close/flush errors are discarded

- **Severity:** Medium
- **Status:** Confirmed — **partial file on mid-write kill reproduced live 2026-12-14,
  fixed in `3b6218b`**; close-time ENOSPC remains Potential (see addenda)
- **Location:** `src/ui/capture_output.cpp:12-29`; `src/ui/clipboard_utils.cpp:341-372`
- **Problem:** Both PNG writers write directly to the final path (no temp-file +
  rename) and return success without checking the `QFile` close/flush result.
  A crash/kill mid-encode leaves a truncated PNG at the visible final name
  (cleanup only happens on a clean `writer.write()` failure), and a delayed
  writeback/quota error on close is reported as success.
- **Evidence:** `if (!writer.write(tagged)) { file.remove(); return false; } return true;`
  (`capture_output.cpp:25-29`); same shape in `writePrivateFile`.
- **Suggested fix:** Write to a temp file in the same directory, check close, then
  `rename()` into place (keeping the `NewOnly` uniqueness via `link()`+`unlink()`
  if collision-safety must be preserved); treat close failure as save failure.
- **Addendum — live reproduction (2026-12-14):**
  - *Code (Q1):* both `savePng` copies (`src/ui/capture_output.cpp:12-29`,
    `src/ui/clipboard_utils.cpp:356-372`) and `writePrivateFile` (`:341-354`) open
    the final path `WriteOnly|NewOnly` 0600, check `setPermissions` and
    `writer.write()`/`file.write()`, remove on those failures, then `return true`
    with **no `flush()`/`close()` check** (destructor close result discarded),
    no temp file, no rename, no fsync.
  - *Crash/kill mid-encode:* reproduced — an inotify watcher SIGKILLed the UI the
    instant the target file was created; a **0-byte `collide.png` remained at the
    final visible path** (launcher reported UI exit 137). QImageWriter buffering
    meant zero bytes had flushed, but with a larger/slower encode a non-zero
    truncated PNG is equally possible; either way no cleanup runs on kill.
  - *Clean write failures leave nothing:* `save_dir=/dev/full` (open fails
    ENOTDIR) and a 290-char filename template (open fails ENAMETOOLONG) both
    showed the same generic error with an empty output dir. An `RLIMIT_FSIZE`
    write failure inside the UI also left nothing (write error → `remove()` path;
    UI later died by SIGXFSZ, exit 153) — clean-failure cleanup works.
  - *Full-disk ENOSPC mid-write / close-time writeback errors:* **Potential** —
    not safely simulatable here (would need a filled filesystem or mount
    privileges); in code the unchecked close means a delayed-allocation failure
    at close would be reported as success.
- **Addendum — fix (2026-12-14, `3b6218b`):** All PNG/private writes go through one
  shared atomic writer (`writeFileAtomically` in `src/ui/clipboard_utils.cpp`):
  hidden temp in the target directory (`.<name>.tmpXXXXXX`, mkstemp 0600), checked
  write/flush/fsync/close (`::close` on a dup'd fd since `QFile::close` returns
  void), publish via `link()` (existing target never overwritten), temp unlinked,
  directory fsynced best-effort. Filesystems without hard links
  (EPERM/EOPNOTSUPP/EXDEV/EMLINK) fall back to exclusive-create + checked copy +
  fsync (never overwrites; created target removed on failure). The two duplicate
  `savePng` copies are merged; screenshots keep sRGB tagging, private clipboard/
  OCR PNGs stay untagged (pixel round-trip preserved — caught by
  `ocrWorkerRefinesBeforeSelection` during development). Verified live: normal
  save 0600 with no temp leftovers; mid-encode SIGKILL now leaves **no file at the
  final path** (only the hidden temp orphan, cleaned manually in the test);
  read-only directory fails cleanly with an empty listing. Unit tests assert
  pixel-identical round-trip, permissions, and no-temp-leftover on
  success/collision/read-only paths. ENOSPC-at-close remains Potential (fsync
  now surfaces most delayed-allocation errors before publish).

### F10 — Clipboard snapshot-restore loses the user's original clipboard on two fallback paths

- **Severity:** Medium
- **Status:** Confirmed, fixed 2026-12-21 (regression test `clipboard-restore`; not tried in a live session)
- **Location:** `src/ui/clipboard_utils.cpp:276-307, 643-662, 727-733, 771-815`
- **Problem:** The snapshot/restore feature (restore the pre-capture clipboard after
  the thumbnail closes) has two holes:
  1. `copyImageToClipboard()` — the fallback when detached `wl-copy` fails — never
     writes the `.selection` digest marker, so `restoreClipboardSnapshot()` treats
     the missing marker as a mismatch and *discards* the snapshot instead of
     restoring the user's original clipboard.
  2. In restore itself, if re-copying the image via `wl-copy` fails, execution falls
     through to a Qt `QMimeData` rebuild that re-adds text/html/URLs/color but never
     the image — an image-only original clipboard is lost, and the snapshot files
     are deleted anyway.
- **Evidence:** `copyImageToClipboard` Qt fallback at `:653-662` (no
  `saveClipboardSelection` call, unlike the detached path at `:301-303`);
  mismatch→discard at `:730-733`; image-less rebuild at `:801-815`.
- **Suggested fix:** Write the selection marker on every successful copy path
  (compute the digest from the PNG bytes for the Qt fallback), and keep/retry the
  snapshot when the image rebuild fails rather than deleting it.

### F11 — Trusted-executable check is blind to POSIX ACLs

- **Severity:** Medium
- **Status:** Potential (requires ACLs in play); **not a bug, 2026-12-23**
- **Location:** `src/shared/trusted_path.cpp:50-52, 76, 100`
- **Problem:** `parentChainTrusted()`/`trustedExecutablePath()` reject group/other-
  writable mode bits and untrusted owners, but never consult ACLs. A directory or
  file with mode `0770` plus an ACL entry granting write to another user/group
  passes every check, and a helper found there (`wl-copy`, `notify-send`, OCR
  engines) would be executed with the user's privileges.
- **Evidence:** only `st_mode & 0022` and owner checks exist in the file; no
  `acl_*`/`system.posix_acl_access` usage anywhere in `src/`.
- **Suggested fix:** Also inspect `system.posix_acl_access` (or `getacl`) entries and
  reject write grants for anyone other than the owner/root, mirroring the mode check.
- **Addendum (2026-12-23):** The kernel stores the ACL mask in the group mode bits. An ACL entry that effectively grants write access therefore always sets `0020`, which the mode check already rejects; without that bit the entry grants no write access. `hyprcapture-trusted-path-test` covers both cases and passed before any change.

### F12 — Child `PATH` is assembled from unvalidated `$USER`/`$HOME`-derived directories

- **Severity:** Medium
- **Status:** Potential (requires attacker influence over the UI environment); fixed 2026-12-21 (test `hyprcapture-security-test`)
- **Location:** `src/ui/clipboard_utils.cpp:43-68, 467-480`; consumed e.g. `src/ui/result_thumbnail.cpp:569-579`
- **Problem:** `trustedSystemProgramImpl()` interpolates the raw `USER` env var into
  `/etc/profiles/per-user/<USER>/bin`, and `trustedProcessEnvironment()` builds the
  child `PATH` from that list (plus profile dirs) without validating the directories
  themselves. The resolved *main* program is still protected by absolute-path +
  owner/mode checks, but PATH-based helper resolution inside script helpers such as
  `xdg-open` is not: a crafted `USER=../../tmp/evil` puts an attacker-writable
  directory on the child's `PATH`. Precondition is control of the UI process
  environment, which is why this is Potential rather than Confirmed.
- **Evidence:** `qEnvironmentVariable("USER")` interpolated at `:57-58`;
  `PATH` assembled from the same unvalidated list at `:467-480`.
- **Suggested fix:** Validate `USER` against `[A-Za-z0-9._-]+` (no `/`), or run each
  candidate directory through the same trusted-directory checks before adding it.

### F13 — Detached `wl-copy` "success" means only that spawning succeeded

- **Severity:** Low
- **Status:** Confirmed semantics; **accepted 2026-12-23**
- **Location:** `src/ui/clipboard_utils.cpp:276-307, 643-651`
- **Problem:** `copyFileWithWlCopyDetached()` returns `startDetached()` result; the
  digest marker is saved and, with `removeAfterCopy`, the source file is unlinked
  before `wl-copy` has been observed to read anything or acquire the selection.
  If `wl-copy` then dies (bad `--type`, display gone), callers report success, the
  clipboard is unchanged, and restore later discards the snapshot on digest
  mismatch (compounding F10).
- **Evidence:** `const bool started = process.startDetached(); … QFile::remove(path); return started;` (`:301-305`).
- **Suggested fix:** Acceptable as-is if documented, but consider verifying the child
  survived briefly (or not unlinking the source until the selection is confirmed).
- **Addendum (2026-12-23):** No change. If `wl-copy` dies after starting, the clipboard keeps its old content and the digest check prevents a wrong restore. The capture itself is saved separately when saving is on.

### F14 — `notify-send` is invoked without a `--` separator

- **Severity:** Low
- **Status:** Confirmed (missing separator); **fixed 2026-12-23**
- **Location:** `src/ui/screenshot_notification.cpp:41-57, 73-84`
- **Problem:** Title/body expanded from user templates (including window titles,
  which are application-controlled strings) are appended as positionals with no
  `--`. A title beginning with `-` is parsed as an option. Impact is limited to
  notification manipulation (argv array, no shell; program is trusted), but the fix
  is free.
- **Evidence:** `arguments << title << body;` with no separator (`:54`).
- **Suggested fix:** Insert `"--"` before the title/body positionals. (Also: the
  `waitForStarted` timeout path at `:30-31` returns without the kill/wait the
  finish-timeout path performs.)
- **Addendum (2026-12-23):** `--` now precedes title and body, and a child that misses the start timeout is killed. Test: `screenshot-notification`.

### F15 — Clipboard subprocesses: unread pipes and unchecked kill-wait

- **Severity:** Low
- **Status:** Potential; **hardened 2026-12-23**
- **Location:** `src/ui/clipboard_utils.cpp:178-210, 286-327`
- **Problem:** `copyBytesWithWlCopy()`/`clearWithWlCopy()` never redirect
  stdout/stderr (contrast `:236`, which uses `nullDevice()`), so a helper flooding
  stderr fills the pipe and stalls until the kill path. On timeout the code does
  `kill(); waitForFinished(500); return false;` without checking that wait — a child
  in uninterruptible sleep outlives the function.
- **Evidence:** no `setStandardOutputFile/ErrorFile` in those helpers; unchecked
  `waitForFinished(500)` after `kill()`.
- **Suggested fix:** Redirect both streams to the null device (as elsewhere) and
  detach/log if the post-kill wait times out.
- **Addendum (2026-12-23):** Not reproduced: `QProcess` drains the pipes while waiting, so a noisy helper costs memory but does not stall. Both streams now go to the null device anyway.

### F16 — `supervised_process`: terminate path can leak a zombie; helper is not RAII

- **Severity:** Low
- **Status:** Confirmed code behavior; **fixed 2026-12-23**
- **Location:** `src/shared/supervised_process.cpp:89-135`; `src/shared/supervised_process.hpp:16-20`
- **Problem:** On the `terminate()` path, after `kill(-pid, SIGKILL)` the code does a
  single `waitpid(..., WNOHANG)` and discards the pid — a child that has not died
  yet (normal with default `SIGCHLD` disposition) is never reaped. With no terminate
  predicate, `waitSupervisedProcess()` blocks with no timeout (mitigated in the one
  production caller, which pre-kills the group at `src/shared/ocr_engine.cpp:151-152`).
  The struct holds an fd and pid with no destructor, so an abandoned instance leaks both.
- **Evidence:** single `WNOHANG` wait at `:103`; plain-field struct in the header.
- **Suggested fix:** Loop-reap with a short deadline after SIGKILL; give the struct a
  destructor that closes the fd and best-effort reaps.
- **Addendum (2026-12-23):** The zombie was reproduced. The killed child is now reaped for up to 500 ms. No destructor was added: the only production caller always waits. Test: `hyprcapture-supervised-process-test`.

### F17 — Annotation canvas gesture state can survive focus loss and act on hover

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/ui/annotation_editor.cpp:931-971, 977-1012, 1102-1106`
- **Problem:** Draft/drag/resize state is cleared only by the normal release path;
  `focusOutEvent()` resets only space/pan. If a release is lost during a
  focus/pointer transition, later hover moves (no button pressed) can continue a
  pen draft, move an annotation, or trigger capture-rectangle resizing, because
  `mouseMoveEvent()` checks state flags without checking buttons (`:934-938, 951-970`).
- **Evidence:** clearing only in `mouseReleaseEvent()` (`:977-1012`);
  `focusOutEvent()` resets only `m_spaceDown`/`m_panning` (`:1102-1106`).
- **Suggested fix:** Clear draft/drag/resize state in `focusOutEvent()` too, and/or
  require `event->buttons()` in the move handlers.
- **Addendum (2026-12-23):** Reproduced. Losing focus now ends draft, move and resize gestures. Also fixed: deleting an annotation while moving it made undo restore the half-moved position. Test: `annotation-editor`.

### F18 — Live Text space/pan flags are not reset when the layer turns off

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/ui/live_text_layer.cpp:130-145, 329-352, 362-370`; `src/ui/live_text_layer.hpp:43-54`
- **Problem:** `turnOff()` resets selection state but not `m_panning`/`m_space`, and
  there is no focus-out handler. If Space or a middle-button pan is held through
  turn-off/hide and the release lands on the underlying canvas, the stale flag
  survives into the next OCR activation and misroutes the first click/move.
- **Evidence:** `turnOff()` resets only `m_selecting` (`:130-131`); pan forwarding
  depends directly on the flags (`:331, 341-350`); no `focusOutEvent` override exists.
- **Suggested fix:** Reset `m_panning`/`m_space` in `turnOff()` and on focus-out.
- **Addendum (2026-12-23):** Reproduced. The flags are reset on turn-off and on focus loss. Test: `annotation-editor`.

### F19 — Partial artifact/session files escape cleanup after write failures

- **Severity:** Low
- **Status:** Confirmed cleanup omission; zero-length-write spin Potential; **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:479-508, 1052-1059, 1169-1172, 1211-1214`
- **Problem:** `writeExclusive()` creates the file, then may fail in `write`/`fsync`/
  `close`. Artifact-write failure cleans up with an *empty* file list, and
  session-write failure omits the possibly-created partial `session.json`;
  `cleanupSession()` unlinks only listed files, so `rmdir()` fails and the temp
  directory is stranded. Separately, `writeExclusive()` loops forever if `write()`
  returns 0 (the sibling `appendConfigLog()` explicitly guards this at `:695-698`).
- **Evidence:** `cleanupSession(root, directory, {})` at `:1171`;
  `{artifactPath}` (no sessionPath) at `:1213`; no zero-write check in the write loop.
- **Suggested fix:** Always pass both paths to cleanup on failure (unlink of a
  nonexistent file is harmless), and treat a 0-byte write as an error.
- **Addendum (2026-12-23):** Reproduced with a file size limit. Cleanup always covers both files, and a write without progress is an error. Test: `launcher-robustness`.

### F20 — Shared runtime-root removal races concurrent runs

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:1052-1059, 1150-1164`
- **Problem:** All runs for a UID share `$XDG_RUNTIME_DIR/hyprcapture-<uid>`;
  cleanup (and the `mkdtemp` failure path) call `rmdir(root)`. That succeeds if
  another process is between `ensurePrivateDirectory(root)` and its `mkdtemp()` and
  has not yet created its subdirectory — the other run's `mkdtemp()` then fails
  with `ENOENT`. Narrow window, but two captures launched together (or a capture
  racing a pin launch) can hit it.
- **Evidence:** `rmdir(root.c_str())` in `cleanupSession()` (`:1057`) and on the
  `mkdtemp` failure path (`:1162`).
- **Suggested fix:** Simply never `rmdir` the shared root (it is per-user and
  harmless to leave), or retry `mkdtemp` once after re-ensuring the root.
- **Addendum (2026-12-23):** The launcher no longer removes the shared per-user directory. Test: `launcher-robustness`.

### F21 — Relative `XDG_CONFIG_HOME`/`XDG_STATE_HOME`/`HOME` values are accepted for config and log paths

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:455-460, 586-613`; `src/shared/config.cpp:28-34`
- **Problem:** `runtimeBase()` correctly rejects a non-absolute `XDG_RUNTIME_DIR`,
  but config/log paths accept relative environment values and concatenate them, so
  they resolve beneath the process's current working directory. The
  `NIRICAPTURE_CONFIG` override likewise accepts relative paths despite its comment
  describing an absolute path. Matters only when launched with an untrusted CWD and
  nonstandard environment.
- **Evidence:** `homeDirectory()`/`launcherConfigPath()`/`launcherStateLogPath()`
  accept any non-empty value (`:586-608`).
- **Suggested fix:** Require absolute paths (as `runtimeBase()` does) and ignore
  relative values with a warning.
- **Addendum (2026-12-23):** Reproduced. Relative `HOME`, `XDG_CONFIG_HOME`, `XDG_STATE_HOME` and `NIRICAPTURE_CONFIG` values are ignored. Test: `launcher-robustness`.

### F22 — Unsupported `$XDG_*` variables and `~` without `HOME` remain literal relative paths

- **Severity:** Low
- **Status:** Confirmed; **fixed 2026-12-23**
- **Location:** `src/shared/config.cpp:96-105, 265-284`; `examples/config.ini:18-20`
- **Problem:** `expandUserPath()` expands an `$XDG_*` token only if found in
  `user-dirs.dirs` or one of two hard-coded fallbacks (`XDG_PICTURES_DIR`,
  `XDG_VIDEOS_DIR`); otherwise it returns the literal string — e.g.
  `save_dir = $XDG_DATA_HOME/shots` becomes a relative directory literally named
  `$XDG_DATA_HOME/shots` under the CWD. Same for `~` when `HOME` is unset. The
  example config claims `$XDG_*` tokens are supported generally.
- **Evidence:** fallthrough `return std::filesystem::path(p)` at `:284`.
- **Suggested fix:** Fall back to the corresponding `XDG_*_HOME` environment values
  (with sane defaults), and warn when expansion is impossible instead of silently
  using the literal token.
- **Addendum (2026-12-23):** Reproduced. All standard `XDG_*_HOME` and `XDG_*_DIR` names expand, and a `save_dir` that cannot be expanded is reported and the previous value kept. Tests: `launcher-robustness`, `hyprcapture-config-test`.

### F23 — Niri logical-geometry fields are consumed with unchecked `get<double>()`

- **Severity:** Low
- **Status:** Potential (valid `niri` output won't trigger it); **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:426-437`
- **Problem:** Presence is checked and `transform` is type-checked, but
  `x/y/width/height/scale` are not checked with `is_number()`. A string/object/null
  in any of them makes nlohmann's `get<double>()` throw, and with no surrounding
  try/catch the launcher terminates with an exception instead of its usual
  printed error + exit 1.
- **Evidence:** `output.x = logical["x"].get<double>();` etc. at `:432-436`.
- **Suggested fix:** Check `is_number()` for all five fields (and use non-throwing
  access), matching the existing validation style.
- **Addendum (2026-12-23):** Reproduced as an abort. Non-numeric fields are now a normal error. Test: `launcher-robustness`.

### F24 — Protocol encoder can produce JSON its own decoder rejects

- **Severity:** Low
- **Status:** Confirmed asymmetry (launcher's own defaults avoid it); **fixed 2026-12-23**
- **Location:** `src/shared/protocol.cpp:42-48, 58-67, 221-229`
- **Problem:** Most fields are bounded/clamped on encode, but OCR fields are inserted
  raw: an OCR command >65536 bytes or timeout outside 1..86400 encodes fine and then
  fails `parseDefaults()`. Geometry has the same shape: `rectJson()` clamps
  width/height with minimum 0 while `rectValue()` requires ≥1.0, so an in-memory
  0×0.5 rect encodes but cannot decode. The launcher self-validates (`:1202-1210`)
  so its own path is safe today; the asymmetry is a trap for future callers.
- **Evidence:** raw `ocrCommand`/`ocrTimeout` insertion (`:63-65`) vs bounded
  parsing (`:224-226`); `boundedDouble(...,0.0,…)` (`:46-47`) vs minimum 1.0 (`:173-174`).
- **Suggested fix:** Apply the same bounds/clamps in the encoder (or assert in debug).
- **Addendum (2026-12-23):** Reproduced. Rectangles are clamped to the decoder minimum, and invalid OCR settings are encoded as OCR off. Test: `hyprcapture-config-test`.

### F25 — Protocol bounds each artifact individually, not the session total

- **Severity:** Low
- **Status:** Potential (defense-in-depth); **fixed 2026-12-23**
- **Location:** `src/shared/protocol.cpp:19-23, 260-281`; `src/ui/main.cpp:432-441`
- **Problem:** A session may declare 64 monitors × 32768×32768 artifacts = 4 GiB of
  RGBA each before the artifact file itself is considered. `artifactPath` is only
  length-checked (not absolute/private) by the decoder; the UI additionally checks
  private-runtime-ness only for the session JSON file, after which decoded paths go
  straight to the overlay loader (which does enforce per-file size/private checks —
  see Positives). The trusted launcher never produces such a session, so this is a
  protocol-boundary hardening item.
- **Evidence:** `MAX_SESSION_MONITORS=64`, `MAX_ARTIFACT_DIMENSION=32768` (`:20-23`);
  string-only path check (`:268`).
- **Suggested fix:** Add a total-pixel budget across monitors in the decoder and
  require absolute artifact paths.
- **Addendum (2026-12-23):** The decoder requires absolute artifact paths and limits a session to 768 MiB of pixels, the same limit the overlay uses. Test: `hyprcapture-config-test`.

### F26 — Config size cap is racy; launcher log grows without bound

- **Severity:** Low
- **Status:** Confirmed (no log rotation); Potential (size race); **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:665-706, 790-815`
- **Problem:** The launcher `stat()`s the config and rejects >64 KiB, then reopens and
  reads with `getline()` and no cumulative recheck — replacement/growth between the
  two can bypass the cap, and one huge line is allocated before value checks run.
  Separately, `appendConfigLog()` appends every warning forever with no rotation or
  cap; a broken config relaunched often grows `launcher.log` indefinitely.
- **Evidence:** stat-then-reopen at `:801-815`; unconditional `O_APPEND` writes at `:678-685`.
- **Suggested fix:** Read via the already-open fd with a byte budget; truncate/rotate
  the log past a few hundred KiB.
- **Addendum (2026-12-23):** The config is checked and read through one descriptor with a byte limit, and the log restarts once it passes 256 KiB. The log case was reproduced; the size race was not. Test: `launcher-robustness`.

### F27 — Notification-child wait mishandles `EINTR` and can hang after SIGTERM

- **Severity:** Low
- **Status:** Confirmed; **fixed 2026-12-23**
- **Location:** `src/launcher/main.cpp:708-724`
- **Problem:** `waitForNotificationProcess()` treats every negative `waitpid` result
  (including `EINTR`) as terminal failure and leaves the child unreaped. At the
  deadline it sends SIGTERM then blocks in `waitpid()` with no SIGKILL escalation
  and no `EINTR` retry — a `notify-send` ignoring SIGTERM hangs launcher exit (this
  runs from `ConfigWarningNotifier`'s destructor, so it delays actual exit).
- **Evidence:** `if (result < 0) return false;` (`:715-716`);
  `kill(pid, SIGTERM); waitpid(pid, &status, 0);` (`:718-719`).
- **Suggested fix:** Retry on `EINTR`; escalate to SIGKILL after a grace period.
- **Addendum (2026-12-23):** Reproduced: a `notify-send` that ignores SIGTERM delayed exit by its full 14 s runtime. It is now killed at the 5 s deadline. Test: `launcher-robustness`.

### F28 — Watermark loading mutates a process-global limit and converts offsets unchecked

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/ui/watermark.cpp:226-242, 285, 358-373, 429-435`
- **Problem:** (1) `loadFileWatermark()` raises/lowers the process-global
  `QImageReader::allocationLimit()` around `read()` — not thread-safe; a concurrent
  decode (watermark application happens on GUI and save-worker threads) sees the
  wrong limit. (2) Offset parsing ends in `static_cast<int>(std::round(x))` with no
  finite/range check (unlike the width path at `:285`); a several-hundred-digit
  token overflows to infinity, and float→int conversion of that is UB. Self-inflicted
  via own config, hence Low. (3) SVG refusal is by suffix only; SVG bytes in a
  `.png`-named file still reach the SVG image plugin.
- **Evidence:** global limit set/restore at `:368-372`; unchecked cast at `:435`;
  suffix check at `:358-360`. (Bounds before decode are otherwise good: 16 MiB cap,
  dimension/pixel limits at `:244-268`.)
- **Suggested fix:** Decode on one thread or use a reader without global state;
  range-check offset results like width; sniff content type, not just suffix.
- **Addendum (2026-12-23):** The process-wide allocation limit is no longer touched, offsets are clamped, and SVG is detected from the content. The disguised SVG was reproduced. Test: `hyprcapture-watermark-test`.

### F29 — Thumbnail: blocking portal call on the GUI thread; portal cancel treated as success

- **Severity:** Low
- **Status:** Confirmed; **fixed 2026-12-23**
- **Location:** `src/ui/result_thumbnail.cpp:366-367, 494-499, 582-602`
- **Problem:** `openWithPortal()` makes a blocking DBus call (1000 ms) on the GUI
  thread and returns true on any reply — but the portal reply only means the request
  was created; cancelling the chooser still closes the thumbnail as if opened.
  Separately, `closeEvent()` unconditionally calls `qApp->quit()` (`:498`); with the
  current one-thumbnail-per-process model that is intended, but it makes any future
  multi-thumbnail use terminate all surfaces.
- **Evidence:** `QDBus::Block, 1000` call at `:600`; `return reply.type() == ReplyMessage` (`:601`);
  unconditional quit at `:498`.
- **Suggested fix:** Make the portal call asynchronous (or accept the 1 s freeze
  knowingly), and gate `qApp->quit()` on this being the last thumbnail surface.
- **Addendum (2026-12-23):** Reproduced on a private bus. The portal call is asynchronous and the thumbnail stays until the chooser answers; cancelling keeps it. Not tried with the real chooser. Test: `thumbnail-portal`.

### F30 — Dead code, unused helpers, and deprecated API uses (build warnings)

- **Severity:** Low
- **Status:** Confirmed; **mostly fixed 2026-12-23**
- **Location:** `src/shared/audio_timeline.hpp`, `src/shared/sdr_video.hpp`, `src/shared/rgba_transform.*`, `src/ui/main.cpp:129-140, 223`, `tests/save_action_test.cpp:229`
- **Problem:** Several files/helpers are unreferenced by any shipped target, and a
  clean build emits 4 warnings evidencing them:
  - `audio_timeline.hpp` and `sdr_video.hpp`: zero `#include` sites tree-wide.
  - `sdr_resolve_shader.hpp`: only included by the standalone `tools/hdr-latency` benchmark.
  - `rgba_transform`: compiled only into its own test (`CMakeLists.txt:219-224`); no production target uses it.
  - `pathIsUnderDirectory()`/`trustedDirectory()` in `src/ui/main.cpp:129-140` are defined but never called (`-Wunused-function`).
  - Deprecated `LayerShellQt::Shell::useLayerShell()` (`src/ui/main.cpp:223`, guarded for Qt ≥6.6 but still warning on Qt 6.12) and deprecated `QContextMenuEvent` ctor in tests.
- **Evidence:** grep shows no includers; full-build warning log (see Testing Results).
- **Suggested fix:** Delete the dead headers/helpers (git history is the backup), drop
  or test-only the rgba transform, and remove the deprecated calls behind their
  version guards.
- **Addendum (2026-12-23):** The unused helpers and deprecated calls are gone and the build has no warnings. `rgba_transform` is still only used by its own test.

### F31 — Documentation describes the pre-strip project in places

- **Severity:** Low
- **Status:** Confirmed
- **Location:** `README.md:60-66`, `docs/todo.md` (final section), `docs/` + `tools/hdr-latency/`
- **Problem:** (1) README states the plugin sources "stay in the tree" and can be
  built with `-DNIRICAPTURE_BUILD_PLUGIN=ON` — `src/plugin/` was deleted in Stage A
  and no such option exists in CMake. (2) The README Arch dependency line still
  lists `libpulse libpipewire ffmpeg fftw`, which current CMake does not require
  (Stage C dropped them) — users install unneeded packages. (3) `docs/todo.md`
  still lists window capture under "still being removed" (done in Stage F).
  (4) `docs/` (~1.2 MiB, 28 Markdown files) plus `tools/hdr-latency/` document and
  benchmark HDR/scroll/plugin features that no longer exist in the build, which
  misleads contributors about what is maintained.
- **Evidence:** `ls src/plugin` → missing; `grep BUILD_PLUGIN CMakeLists.txt cmake/` → no hits;
  `grep pulse|pipewire|ffmpeg|fftw CMakeLists.txt cmake/Dependencies.cmake` → no hits;
  README lines 60-66 quoted in audit notes.
- **Suggested fix:** Update the README build section (deps + remove plugin paragraph),
  fix the todo section, and either archive the HDR/scroll docs under a clearly-marked
  `docs/archive/` or delete them in a dedicated cleanup commit.

### F32 — Hard single-monitor limitation in the launcher

- **Severity:** Low
- **Status:** Confirmed; **open by design**
- **Location:** `src/launcher/main.cpp:411-414`
- **Problem:** `queryNiriOutput()` rejects any session where niri reports more than
  one output ("single monitor only"). Multi-monitor niri users cannot capture at
  all, even though the UI/protocol already model multiple monitors
  (`MAX_SESSION_MONITORS`, per-monitor artifacts). The error message is clear, so
  this is a capability gap rather than a silent failure.
- **Evidence:** `if (outputs.size() != 1) { error = "single monitor only: …"; return false; }`.
- **Suggested fix:** Document the limitation prominently in the README (it currently
  only says "focused output"), or lift it by freezing each output and emitting one
  artifact per monitor.
- **Addendum (2026-12-23):** The launcher still needs exactly one enabled output. Fixed 2026-12-23: outputs that are switched off no longer count as monitors. Real multi-monitor capture is not implemented and could not be tested here.
- **Addendum (2026-12-28):** The restriction is lifted: the launcher captures the focused output however many are enabled, and "active" thumbnails open on the captured screen. Tests: `launcher-robustness` (two fake outputs, and the real UI on two offscreen screens). UNTESTED on real multi-monitor hardware. One capture across several outputs is still not implemented.

### F33 — Saved-filename component length is unbounded (fails with generic error)

- **Severity:** Low
- **Status:** Confirmed (missing bound); traversal itself is not exploitable; **fixed 2026-12-23**
- **Location:** `src/ui/capture_output.cpp:101-102`; delegate `src/shared/config.cpp:336-361`
- **Problem:** The expanded template output is used as a filename with no truncation
  to the 255-byte component limit. A long literal/`strftime` template yields
  `ENAMETOOLONG` at save time, reported only as the generic "check the output
  directory" error. (Traversal is properly closed: window variables are sanitized
  and ≤128 bytes, the name is basename-clamped with an empty/`.`/`..` fallback, and
  `uniqueOutputPath` re-derives from `fileName()`.)
- **Evidence:** no length check at `capture_output.cpp:101-102`; sanitize/clamp at `config.cpp:287-361`.
- **Suggested fix:** Truncate the final component to ≤255 bytes (preserving the
  extension and uniqueness suffix) before opening.
- **Addendum (2026-12-14):** Reproduced live with a 294-byte filename template:
  generic "Could not save the image…" error, nothing written, Escape exits 0.
  **Not fixed** by the F08/F09 commits (length truncation left as-is); generic
  error text also does not distinguish ENAMETOOLONG/ENOTDIR/permission causes.
- **Addendum (2026-12-23):** Names are shortened to 220 bytes on a character boundary, which leaves room for suffixes. Also fixed: a template such as `shot %H.%M.%S` lost everything after the last dot. Test: `save-action`.

### F34 — Pre-existing test failures are environment-fragile assertions

- **Severity:** Low
- **Status:** Confirmed, fixed 2026-12-21 (assertion relaxed to the intent; pinned-image runs without the desktop platform theme)
- **Location:** `tests/annotation_editor_test.cpp:444, 481`; `tests/pinned_image_test.cpp:64`
- **Problem:** Three subtests fail on this machine (Qt 6.12.1, offscreen):
  two assert a `QSpinBox`'s inner `QLineEdit` width equals the spinbox width
  (actual 33 vs 36 and 65 vs 70 — style/padding-dependent), and one asserts a
  synthetic hover produces zero paint damage (the production code at
  `src/ui/pinned_image.cpp:154-167` only repaints when close-button hover state
  changes, so the failure appears to be offscreen paint-delivery timing, not a
  product repaint bug). These failures mask real regressions by training everyone
  to ignore red.
- **Evidence:** failure output in Testing Results; hover code path reviewed.
- **Suggested fix:** Relax the width asserts to tolerance/functional checks
  (value renders, no native arrows) and make the pinned test drain initial paint
  events before installing the observer (or assert damage ⊆ close rect after hover).

### F35 — Predictable fallback runtime directories can be squatted (local DoS)

- **Severity:** Low
- **Status:** Potential (normal logind sessions unaffected); **accepted 2026-12-23**
- **Location:** `src/ui/clipboard_utils.cpp:93-109, 447-458`
- **Problem:** `privateRuntimeRoot()` falls back from `XDG_RUNTIME_DIR` to `/dev/shm`
  and `QDir::tempPath()`, creating a predictable `hyprcapture-<uid>` directory.
  `ensurePrivateDirectory()` correctly rejects symlinks/foreign-owned dirs, but a
  local attacker pre-creating that name (owned by themselves) makes every base fail:
  `runtimeFile()` returns empty and temp clipboard/snapshot writes silently fail.
  The `XDG_RUNTIME_DIR` itself is likewise only checked for exists/isDir, never
  ownership/mode.
- **Evidence:** fallback chain at `:93-109`; existence-only check at `:101-103`.
- **Suggested fix:** Validate `XDG_RUNTIME_DIR` ownership/mode (0700, owned by euid)
  like the launcher does; consider a randomized suffix for fallback bases.
- **Addendum (2026-12-23):** No change. The failure is closed (no file is written to a foreign directory) and only affects sessions without `XDG_RUNTIME_DIR`. A random suffix would stop the launcher, UI and thumbnail from finding the same directory.

### F36 — PaddleX OCR request body has no input-size cap

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/shared/ocr_api.cpp:205-228, 294-302`; `src/shared/ocr_engine.cpp:244-255`
- **Problem:** `bodyFile()` streams the entire input image into a base64 JSON file in
  the private runtime (tmpfs) directory before starting curl. Upstream validation
  checks only "readable regular file". A very large or concurrently growing file
  produces a proportionally larger temp file that can fill the runtime tmpfs; the
  OCR deadline is checked only between reads.
- **Evidence:** read-until-EOF loop at `ocr_api.cpp:214-225`; regular-file-only check at `ocr_engine.cpp:246-247`.
- **Suggested fix:** Stat the input first and reject above the same limit used for
  clipboard images (e.g. 128 MiB), and check size again after copying.
- **Addendum (2026-12-23):** Input above 128 MiB is rejected before the request file is created, and again if the file grows. Test: `ocr-api-cache`.

### F37 — Live Text paint/hit-test cost scales to the 65,536-run parser maximum

- **Severity:** Low
- **Status:** Potential (hostile/compromised OCR endpoint); **accepted 2026-12-23**
- **Location:** `src/ui/live_text_layer.cpp:261-301`; `src/ui/live_text_layout.cpp:183-202`
- **Problem:** A configured OCR endpoint can return tens of thousands of tiny valid
  results within the (otherwise good) 8 MiB parser cap. Live Text then builds a
  subtracted `QPainterPath` of every run on *every* paint plus per-run draw work,
  and hover scans all runs — finite, but repeated reveal/copy/pulse paints can hang
  the UI for an extended period.
- **Evidence:** `holes` subtraction at `:266-268`; per-run draw loop `:281-301`;
  linear `hit()` scan at `live_text_layout.cpp:186-190`.
- **Suggested fix:** Cache the subtracted path per result set; add a spatial index
  or early-out bounding check in `hit()`.
- **Addendum (2026-12-23):** Measured: subtracting the holes takes under 1 ms and filling takes 5 ms for 100 runs, 51 ms for 1000 and 0.8 s for 16000. Real pages stay in the first range.

### F38 — OCR CLI probe sample is reopened by pathname in an unvalidated runtime directory

- **Severity:** Low
- **Status:** Potential; **fixed 2026-12-23**
- **Location:** `src/ocr/main.cpp:65-86, 118-120`; contrast `src/shared/ocr_engine.cpp:164-181`
- **Problem:** `Sample::create()` accepts any absolute `XDG_RUNTIME_DIR` without the
  ownership/mode validation used by the engine's `PrivateDirectory`, closes the fd,
  and later has the engine reopen the stored pathname. In a shared non-sticky
  directory supplied via the environment, another local process could replace the
  sample between creation and use.
- **Evidence:** absoluteness-only check before `mkstemp` at `:69-77`; path passed to
  `runOcrEngine` at `:118-120`; the engine side validates (`PrivateDirectory`, `:170-179`).
- **Suggested fix:** Reuse the engine's `PrivateDirectory` validation in the CLI, and
  keep the sample fd open / pass by fd where possible.
- **Addendum (2026-12-23):** The probe image is created in its own `0700` directory below a private runtime directory or `/tmp`. Checked by running the probe; there is no dedicated test.

### F39 — Filename-template and config edges are handled, but `include_cursor`/`remember_settings` are dead surface

- **Severity:** Low
- **Status:** Confirmed; `remember_settings` removed 2026-12-21, `include_cursor` still open; **`include_cursor` left as documented**
- **Location:** `src/launcher/main.cpp:993-995, 1187-1188`; `src/shared/config.hpp:42-45`; `src/ui/main.cpp:410`
- **Problem:** `include_cursor` and `remember_settings` remain in defaults, the config
  example, and (for remember) a working UI flag, but the launcher warns they are
  unsupported, then forces both off (`session.defaults.includeCursor = false` at
  `:1188` — screencopy is requested with `overlay_cursor = 0` at `:259`;
  `rememberSettings = false` at `:1187`). Users setting these keys (or invoking the
  UI directly with `--remember-settings`) get behavior that silently differs from
  what the flags suggest. This is leftover surface from the strip, kept for
  feasibility evidence but confusing as shipped UX.
- **Evidence:** warning + force-off lines above; no cursor capture path exists in
  the launcher.
- **Suggested fix:** Decide: either wire `overlay_cursor` through (the protocol
  carries the flag already) or remove the keys/flags and document the removal.
  Until then, the current warn-and-ignore is acceptable but should be called out in
  the README's limitations.
- **Addendum (2026-12-23):** The README and example config list the key as unsupported, and the launcher warns about it. Adding cursor capture is a feature decision.

### F40 — Runtime warning on every launch: `QString::arg: 4 argument(s) missing in #toolbar …`

- **Severity:** Low
- **Status:** Confirmed (reproduced via journal + extracted-function harnesses, 2026-12-14) — **fixed in `829caf8`** (see addendum at the end of this finding)
- **Location:** `src/ui/capture_overlay.cpp:335-371` (`toolbarStyleSheet`), called at `:894`
- **Problem:** The toolbar stylesheet template uses distinct placeholders `%1`–`%8`,
  but the `.arg()` call passes **12** values. Qt 6.12's multi-arg `argToQString`
  warns when supplied args exceed distinct placeholders
  (`qWarning("QString::arg: %d argument(s) missing in %ls", numArgs − distinct, …)`),
  hence "4 argument(s) missing" on every launch. No placeholder is unfilled —
  the warning counts the four *surplus* arguments (args 9–12). Substitution maps
  `%1`–`%8` to args 1–8 correctly, so rendering is unaffected (verified live:
  hover/pressed/checked states of the Fullscreen/Region buttons all correct,
  evidence in `~/niricapture-evidence/argwarn-*.png`).
- **Evidence:**
  - Template at `:348-358` uses `%1` (toolbar bg), `%2` (border), `%3` (text/labels),
    `%4` (`QPushButton:hover`), `%5` (`:checked` bg), `%6`/`%7` (`:pressed` color/bg),
    `%8` (`#captureModeButton:checked` and `:pressed` bg). `.arg()` at `:359-370`
    passes 12 values; args 9–12 (`recordArmed`, `recordChecked`, `recordPressed`,
    `mixedColor(window, text, 0.06)`) have no placeholder.
  - Origin: Stage C (`dbf798a`) removed the recording/AEC stylesheet rules that used
    `%9`–`%12` (`#recordToggleButton`, `#recordActiveButton`, `#aecRetest`) but kept
    all 12 arguments. Before Stage C the template used `%1`–`%12` (12 distinct, 12 args, silent).
  - Version check (2026-12-14): `pre-strip` (`c5c9229`) and `5e17372` templates use
    `%1`–`%12` with 12 args — silent in extracted-function harnesses (full builds of
    those commits need the unavailable `hyprland` pkg-config); `2c04a6b` and current
    HEAD warn. First journal occurrence: 2026-12-13 19:54, from a binary built from
    the Stage-C-era tree (template still containing `#dynamicRangeControl`, removed
    in Stage D); Stage C itself committed 2026-12-13 20:04. 88 occurrences in the
    retained journal.
  - Note the warning goes to the journal on this system, not captured stderr —
    grep of stderr files will miss it; use `journalctl --user | grep 'QString::arg'`.
- **Suggested fix:** Drop the four surplus arguments (`capture_overlay.cpp:367-370`)
  and the now-unused `recordArmed`/`recordChecked`/`recordPressed` locals
  (`:344-346`). Output stylesheet is byte-identical; warning disappears.
- **Addendum (2026-12-14):** Fixed in `829caf8` exactly as suggested. Verified:
  generated stylesheet byte-identical before/after (sha256 `f28a8e20…`, 864 bytes,
  extracted-function harness); `journalctl --user --since <marker>` shows zero
  `QString::arg` lines after a fresh launch (marker 2026-12-14 21:59:38); toolbar
  idle/hover/pressed rendering unchanged in live screenshots
  (`~/niricapture-evidence/f40-*.png`); ctest at baseline.

### F41 - Closed thumbnails leave screenshot copies in the runtime directory

- **Severity:** Medium
- **Status:** Confirmed, found in a live run and **fixed 2026-12-23**
- **Location:** `src/ui/main.cpp`, `src/ui/result_thumbnail.cpp`
- **Problem:** Every saved capture left its `thumbnail-preview-*.png` in `$XDG_RUNTIME_DIR/niricapture-<uid>`, and every unsaved one left the full-size `thumbnail-full-*.png`. The directory is usually a tmpfs, so the copies used memory until logout.
- **Fix:** The preview is removed once it is loaded, and an unsaved capture when its thumbnail closes, unless the file was dragged or opened in another program. Test: `thumbnail-cleanup`.

### F42 - Swipe to delete can leave an invisible thumbnail

- **Severity:** Low
- **Status:** Confirmed, reproduced and **fixed 2026-12-23**
- **Location:** `src/ui/result_thumbnail.cpp`
- **Problem:** When the file was already gone or could not be deleted, the image slid out but the surface stayed, with its close timer stopped.
- **Fix:** A missing file counts as deleted, and after a failed deletion the image slides back. Test: `save-action`.

### F43 - The UI wait bound discards unsaved annotations

- **Severity:** High
- **Status:** Confirmed, reproduced and **fixed 2026-12-28**
- **Location:** `src/launcher/main.cpp`, `src/ui/main.cpp`
- **Problem:** The bound added for F03 counted from the launch, so the launcher killed a working editor after ten minutes.
- **Fix:** The UI sends a heartbeat from its event loop over an inherited pipe. The launcher terminates it after one minute of silence. A UI without heartbeats (custom `--ui`) keeps the ten-minute total. Test: `launcher-robustness`.

### F44 - A second launch captures the first overlay

- **Severity:** Medium
- **Status:** Confirmed, reproduced in a nested niri and **fixed 2026-12-28**
- **Location:** `src/launcher/main.cpp`
- **Problem:** Pressing the keybind twice froze the first overlay, toolbar included, and stacked a second one on it.
- **Fix:** The launcher holds a `flock` on `launcher.lock` in the runtime root until the UI is gone; a second launch exits with 1. Test: `launcher-robustness`.

### F45 - Fatal launcher errors are invisible from a keybind

- **Severity:** Medium
- **Status:** Confirmed and **fixed 2026-12-28**
- **Location:** `src/launcher/main.cpp`
- **Problem:** Errors went to stderr only, so a failing keybind appeared to do nothing.
- **Fix:** They are also sent as a desktop notification unless stderr is a terminal. Test: `launcher-robustness`.

---

## Positive Observations

1. **Save exclusivity and permissions are right.** Both PNG writers open with
   `WriteOnly|NewOnly` and owner-only `0600`, remove-on-failure, and set an sRGB
   color space (`src/ui/capture_output.cpp:12-29`, `src/ui/clipboard_utils.cpp:341-372`).
   Pre-planted/symlinked destination names cannot be clobbered.
2. **Filename traversal is closed in depth.** Window class/title are sanitized
   (≤128 bytes, `/`→`-`), the expanded name is basename-clamped with an
   empty/`.`/`..` fallback, and `uniqueOutputPath()` re-derives the name from
   `fileName()` (`src/shared/config.cpp:287-361`, `src/ui/capture_output.cpp:32-49`).
   (Only the 255-byte length bound is missing — F33.)
3. **Session/artifact handling in the launcher is strong.** Absolute
   `XDG_RUNTIME_DIR` required, `0700` owned root enforced via `lstat`,
   per-run `mkdtemp`, `O_EXCL|O_NOFOLLOW|0600` writes with `fsync`, on-disk size
   verification, and a full encode→decode self-validation before spawning the UI
   (`src/launcher/main.cpp:455-508, 460-470, 1150-1215`).
4. **Protocol decoding is thoroughly bounded.** 8 MiB JSON cap, 64-monitor cap,
   per-string byte limits, dimension/coordinate/scale/transform ranges, and
   required-field checks throughout (`src/shared/protocol.cpp:19-24, 127-376`).
   The overlay additionally enforces private-runtime, exact-size, dimension and
   total-byte limits before allocating artifact images (`src/ui/capture_overlay.cpp:444-483`).
5. **Subprocess hygiene in the UI is consistently good.** Helpers are resolved to
   absolute, owner/mode/parent-chain-trusted paths (`src/shared/trusted_path.cpp:64-105`;
   the ACL gap is F11), invoked via argv arrays (no shell anywhere), with a
   sanitized allowlisted child environment that correctly drops `LD_PRELOAD`,
   `PYTHONPATH`, etc. (`src/shared/process_environment.cpp:7-23`). Examples:
   `wl-copy`/`wl-paste`/`notify-send` resolution, OCR engine spawning with
   process-group kill and capped output (`src/shared/ocr_engine.cpp:39-162`).
6. **OCR transport and parsing are defensive.** Unlinked owner-only curl config on
   stdin (no secrets in argv), HTTP/HTTPS-only protocols, `max-filesize` 8 MiB, one
   overall deadline (`src/shared/ocr_api.cpp:276-325`); SAX depth pre-pass (32)
   before DOM parse, polygon/confidence/result bounds (`src/shared/ocr_result.cpp:20-72, 225-347`);
   cache via nonblocking `flock` + `O_NOFOLLOW`/`openat` + atomic rename.
7. **Bad launcher config never blocks capture.** Malformed lines/NULs/unknown keys
   warn (stderr + `0600`/`O_NOFOLLOW` log), invalid booleans keep the previous
   value, numerics are clamped (`src/launcher/main.cpp:665-706, 790-1012`).
8. **Clipboard snapshot discipline** (mechanism, aside from F10/F13): `0700` runtime
   dir with lstat uid/dir checks, `0600` files, digest-gated restore (fail-closed),
   size/count caps enforced on both save and restore (`src/ui/clipboard_utils.cpp:75-154, 571-632`).
9. **Thumbnail deletion is guarded.** The delete action canonicalizes the target
   against the save root / private runtime root before `QFile::remove`
   (`src/ui/result_thumbnail.cpp:161-183, 723-731`), and style values are
   clamped/validated before narrowing or argv construction (`src/shared/thumbnail_config.hpp:13-69`).

---

## Suggested Improvements (not bugs)

| # | Improvement | Benefit | Priority |
|---|---|---|---|
| S1 | Add a CI workflow that configures with `-DBUILD_TESTING=ON`, builds, and runs `ctest` on push/PR. Today the only workflow (`.github/workflows/pages.yml`) builds the docs site — regressions like F34 go unnoticed. | Catches breakage before merge; makes the known-failure baseline explicit. | High |
| S2 | Scope the global `-Wno-narrowing` (and `-Wno-pointer-arith`) suppressions (`CMakeLists.txt:24-34`) to specific targets/files, or fix the narrowing sites. In geometry-heavy code, silent narrowing is exactly where coordinate bugs hide. | Surfaces a class of latent geometry bugs. | Medium |
| S3 | Add a `.clang-tidy` config (cppcheck/clang-tidy binary exists on dev machines but the repo has no config) and run it in CI. | Cheap static-analysis coverage; would have flagged F30-class issues. | Medium |
| S4 | Lift the single-monitor restriction (F32) by freezing every output and emitting per-monitor artifacts (protocol/UI already model this), or document the limitation in the README requirements section. | Removes the largest capability gap for multi-monitor users. | Medium |
| S5 | Archive or delete stale docs/tools for removed features (`docs/hdr-*`, `docs/scroll-*`, `docs/validation/scroll-session/`, `tools/hdr-latency/`, F31) in one dedicated cleanup commit. | Reduces contributor confusion; smaller review surface. | Low |
| S6 | Remove leftover Hyprland names from the child-env allowlist (`HYPRCAPTURE_LOCK_GENERATION`, `HYPRLAND_INSTANCE_SIGNATURE` in `src/shared/process_environment.cpp`) and the `HyprCapture` branding in `--app-name`/warnings (`src/ui/screenshot_notification.cpp:43`). | Hygiene; avoids implying Hyprland integration exists. | Low |
| S7 | Add a protocol `version` field to the session JSON. Launcher and UI ship together today, but a version makes future skew diagnosable instead of silent fallback (F07). | Debuggability. | Low |
| S8 | Resolve the `include_cursor`/`remember_settings` dead surface (F39): wire cursor capture or remove the keys/flags + document. | Removes confusing no-op options. | Low |

---

## Testing Results

**Environment:** Arch/CachyOS, Qt 6.12.1, GCC 16.2.1, niri 26.04, single
1920×1080 output. Fresh configure (`-DBUILD_TESTING=ON`, system packages) into a
throwaway `build-test/` (since removed), full rebuild with the project's
`-Wall -Wextra` flags.

| Check | Result |
|---|---|
| Fresh CMake configure | Passed |
| Full build (clean-first) | Passed; **4 warnings**: deprecated `LayerShellQt::Shell::useLayerShell()` (`src/ui/main.cpp:223`), deprecated `QContextMenuEvent` ctor (`tests/save_action_test.cpp:229`), unused `pathIsUnderDirectory`/`trustedDirectory` (`src/ui/main.cpp:129,135`) — see F30 |
| `ctest` (34 tests) | **32 passed, 2 failed, 2 skipped** (94%) |
| `annotation-editor` | Failed — 2 subtests: `paletteWidthControlsAndRendering` (inner width 33 vs 36, `tests/annotation_editor_test.cpp:444`), `textBoxMovesResizesAndRetainsFormatting` (65 vs 70, `:481`) — style-dependent asserts, F34 |
| `pinned-image` | Failed — "image hover does not repaint the output" (`tests/pinned_image_test.cpp:64`); production hover path only repaints on close-hover change (`src/ui/pinned_image.cpp:154-167`), F34 |
| `in-place-editor` (incl. `selectionGuidesFollowPointerAcrossMonitor`) | Passed (48 passed, 0 failed, 1 skipped) |
| `ocr-live-tesseract`, `ocr-live-paddleocr` | Skipped — engines not installed on this machine (correct `SKIP_RETURN_CODE` behavior) |
| All other suites (config, i18n, ocr-*, security, trusted-path, clipboard-adjacent, thumbnail-style, watermark, save-action, supervised-process, build-dependencies, pin-launch, …) | Passed |
| Lint / clang-tidy / cppcheck | **Not run** — the repo has no `.clang-tidy`/cppcheck config and no `CMAKE_EXPORT_COMPILE_COMMANDS`; binaries exist locally but a project-wide run without a config would produce unfiltered noise (see S3) |
| Live niri session exercise | Not performed during this audit (read-only constraint); behavior claims above are from code inspection plus the offscreen suite. Real-session capture/confirm/editor flows were exercised in the immediately preceding merge verification and behaved as coded. |

---

## Overall Assessment

**Overall: a carefully hardened small tool with no Critical issues, one High
issue, and a long tail of Low robustness/hygiene items.** The security-sensitive
machinery (trusted helper resolution, sanitized child environments, private
runtime files, bounded protocol parsing, `NewOnly`/`0600` writes) is well above
typical hobby-project standard and is the strongest part of the codebase. The
weaknesses cluster in *failure handling and lifetime edges*: what happens when a
save fails (F01), when a child or compositor hangs (F03–F05), and when fallbacks
engage (F07, F10, F13). None of these trigger on the happy path, which is why
they survived — the happy path is also the best-tested part.

**Counts:** 40 findings — **1 High, 11 Medium, 28 Low**; **25 Confirmed, 15 Potential**; 0 Critical. (F40 added 2026-12-14 after the initial audit, which covered compiler warnings only.)
(Severity counts include F11/F12 as Medium-Potential.)

**Fix first, in order:**

1. **F01** — invisible trapped overlay after a failed save. ✅ Fixed in `a4799af`,
   reproduced live first (see F01 addendum).
2. **F02** — Escape commits text annotations. ✅ Fixed in `29dda38` (see F02 addendum).
3. **F08 + F09** — save-path retry and atomic writes. Together they remove the
   "capture lost or truncated PNG" class entirely.
4. **F03–F05** — launcher deadlines/signal forwarding. Prevents hung launches and
   orphaned overlays; straightforward `poll`/`signalfd` plumbing.
5. **F10** — clipboard snapshot restore gaps. Quiet data loss (user's previous
   clipboard) on fallback paths.
6. **S1** — CI build+test workflow, and fix or quarantine the three fragile
   subtests (F34/S1) so red stops being the baseline.
7. Then the Medium-Potential hardening (F11 ACLs, F12 PATH assembly, F06 geometry
   bounds) and the Low cleanup batch (dead code F30, stale docs F31, `notify-send --` F14).

Nothing in this audit requires architectural change; every suggested fix is
local to the file cited.
