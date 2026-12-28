# NiriCapture

Screenshot capture and annotation for the [niri](https://github.com/YaLTeR/niri) Wayland compositor.

NiriCapture is a fork of [HyprCapture](https://github.com/gfhdhytghd/HyprCapture) adapted from Hyprland to niri. It provides a native screenshot workflow for niri: `niricapture-launch` freezes the focused output with `wlr-screencopy`, `niricapture-ui` provides the selection overlay, annotation editor, output rendering, clipboard integration, and result thumbnail, and `niricapture-ocr` provides OCR probe and cache commands. There is no daemon and no Hyprland dependency in the niri build.

## Why NiriCapture matters

Screenshots with quick annotation are an essential desktop utility. NiriCapture focuses on that workflow for niri: freeze the screen, select a region or the full output, annotate if needed, and save or copy the result. It is built directly on Wayland and niri without a compositor plugin or background daemon, addressing the need for a dedicated capture-and-annotation tool in the niri ecosystem.

## Technical overview

- **Capture path:** `niricapture-launch` queries niri for output metadata (`niri msg --json outputs` and `focused-output`), captures the focused output with `zwlr_screencopy_manager_v1` into a `wl_shm` buffer, converts the frame to RGBA, and writes `frame.rgba` and `session.json` into an owner-only directory under `$XDG_RUNTIME_DIR/niricapture-$UID`.
- **UI and editor:** `niricapture-ui` is a Qt 6 application using LayerShellQt. It presents the frozen frame in a layer-shell overlay, embeds the annotation editor (selection and movement, rectangles, ellipses, arrows, lines, pen, highlighter, multiline text, numbered markers, mosaic, spotlight, undo/redo, colors, widths, and light/dark themes), renders the final image, supports watermarks, and drives clipboard output, the result thumbnail, and pinned images.
- **Output and OCR:** Saved output is always PNG. Clipboard output uses `wl-copy` when available with a Qt fallback. OCR is implemented through external programs (Tesseract, PaddleOCR CLI/HTTP API, or a custom command) from a Qt-free engine layer; `niricapture-ocr` exposes probe and API-cache commands.
- **Reliability and safety:** Runtime files and logs are owner-only; launcher config and session JSON are validated with bounded limits; output PNGs are written atomically through a temporary file, fsynced, and published without overwriting existing files (with collision retries); the launcher forwards termination signals, sets a parent-death signal on the UI process, and stops the UI only after it has not responded for one minute (`NIRICAPTURE_UI_WAIT_TIMEOUT_MS` overrides this).

## Features

- Fullscreen and region capture of the focused output
- Immediate frozen desktop image behind the selection overlay
- Annotation editor with selection, rectangles (outlined, filled, rounded, rounded filled), ellipses, arrows (straight, curved, double-headed, double-curved), lines, pen, highlighter, multiline text, numbered markers, mosaic, and spotlight
- Undo/redo, preset and custom colors, stroke width, and light/dark toolbar themes
- Desktop pinning, save-to-file, and Wayland clipboard output, with `wl-copy` when available and a Qt clipboard fallback
- Result thumbnail with open, open with, copy file or image, save, show in folder, delete when allowed, and close actions, plus a quick copy/save row, drag-to-file support, and swipe gestures
- Raster image watermarks (for example PNG or JPG) or built-in presets; external SVG watermark files are ignored
- OCR engine support in the editor (Tesseract, PaddleOCR CLI/HTTP API, or a custom command); off by default, see [OCR](#ocr)
- UI translations for English, Simplified and Traditional Chinese, Japanese, German, French, Spanish, and Korean
- Optional launcher configuration file

Current niri limitations: each capture covers the focused output only, not several monitors at once; window capture, video/animation recording, HDR output, scrolling screenshots, and compositor plugin integration are not supported. Output is always PNG.

## What works and what doesn't

NiriCapture is early software. It has only been run on a single 1920x1080 monitor at scale 1.

**Works on that setup:** region and fullscreen capture, the annotation editor, saving to PNG, clipboard output, and the result thumbnail.

**Does not work:**

- One capture across several monitors: only the focused output is captured.
- Window capture, recording, HDR, scrolling screenshots, and fusion mode. These depended on Hyprland and were removed.
- Capturing the mouse cursor.

**Not verified:**

- More than one monitor on real hardware: capturing the focused one is only covered by simulated tests.
- Fractional or other display scales, and other resolutions.
- OCR with a real Tesseract or PaddleOCR install: the live OCR tests are skipped when the engines are not installed.

## Requirements

Build dependencies:

- CMake 3.19 or newer, `pkg-config`, and a C++23-capable compiler
- Qt 6: Core, Gui, Widgets, Svg, DBus, Network (plus Test when building tests)
- LayerShellQt (`layer-shell-qt`)
- nlohmann-json
- OpenSSL libcrypto and ICU
- GLib/GIO
- Wayland client library and `wayland-scanner`

Runtime dependencies:

- `niri` with `wlr-screencopy` support
- `wl-clipboard` (`wl-copy`) for clipboard output
- `libnotify` (`notify-send`) for screenshot notifications and launcher config warnings
- A desktop notification service if you want notifications to appear
- `xdg-open` for opening saved files and Show in folder from the thumbnail, and an XDG desktop portal for the Open with "Other applications..." chooser

On Arch Linux, the build system lists the corresponding packages when a dependency is missing. A typical starting point is:

```sh
sudo pacman -S --needed cmake pkgconf gcc qt6-base qt6-svg layer-shell-qt \
  nlohmann-json glib2 icu openssl wayland
```

## Build and install

NiriCapture builds the native launcher, UI, and OCR helper; no Hyprland plugin or dependency is included.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$HOME/.local"
```

This installs `niricapture-launch`, `niricapture-ui`, and `niricapture-ocr` into `~/.local/bin`. `niricapture-launch` looks for `niricapture-ui` next to itself, so both must be installed together.

For a development build without installing:

```sh
cmake -S . -B build
cmake --build build -j"$(nproc)"
./build/niricapture-launch
```

## Usage

```sh
niricapture-launch                     # region selection (default)
niricapture-launch --mode fullscreen    # fullscreen capture
niricapture-launch --editor            # open the annotation editor after selection
```

### niri keybinds

Add to `~/.config/niri/config.kdl`:

```kdl
binds {
    // Plain region capture.
    Mod+Shift+S { spawn "niricapture-launch"; }

    // Region capture that opens the annotation editor after selection.
    Mod+Shift+E { spawn "niricapture-launch" "--editor"; }

    // Fullscreen capture.
    Mod+Shift+F { spawn "niricapture-launch" "--mode" "fullscreen"; }
}
```

If `niricapture-launch` is not on `PATH`, use its absolute path in the `spawn` argument.

### Overlay

- **Region**: drag a rectangle. Release captures immediately by default; `--editor` opens the annotation editor for the selection, and `confirm_before_capture = true` waits for Enter or the confirm button before capturing.
- **Fullscreen**: switch the toolbar to Fullscreen mode, then press Enter or click the Fullscreen mode button again to capture. With `confirm_before_capture = true`, the first Enter or Fullscreen-button click arms confirmation; a second Enter or the Capture button completes it.
- **Cancel**: press Esc or click the cancel button.
- The toolbar is anchored near the bottom of the screen and only shows controls relevant to the active mode.
- Crosshair selection guides are shown while selecting a region by default (`selection_guides = true`).

### Annotation editor

Run `niricapture-launch --editor` to open the annotation editor after selecting the capture. The editor shows the capture with any configured watermark applied and renders annotations at the image's native resolution, so exported edits keep their position at the original capture resolution.

The toolbar provides selection and movement, outlined or filled rectangles (including rounded corners), ellipses, straight/curved/double-headed/double-curved arrows, lines, pen, highlighter, multiline text, numbered markers, opaque mosaic, and elliptical spotlight. It also includes undo/redo, preset or custom colors, stroke width, and light/dark toolbar themes.

Text entry stays in a visible box inside the capture overlay. Drag the box or its border to move it, and drag a corner or edge handle to resize it. Enter inserts a new line, Ctrl + Enter confirms, and Esc cancels the text edit.

Use Ctrl + wheel to zoom around the cursor, Space + left drag or middle drag to pan, and Ctrl + 0 to fit the image. Ctrl + Z undoes; Ctrl + Shift + Z or Ctrl + Y redoes. Q opens the color palette. P or Ctrl + P pins the image. **✓** or Enter confirms and continues through the normal save/clipboard flow; **×** cancels without output.

Tool shortcuts: V selection, R rectangle, E ellipse, A arrow, D pen, W line, H highlighter, T text, B numbered marker, G mosaic, Shift + R rounded rectangle, Shift + E filled ellipse, Shift + A curved arrow, Shift + W double-curved arrow, Shift + D filled rectangle, and Shift + B spotlight. Color, stroke width, and toolbar theme are remembered in `$XDG_CONFIG_HOME/niricapture/editor.ini` (or `~/.config/niricapture/editor.ini` when `XDG_CONFIG_HOME` is unset); an existing `~/.config/hyprcapture/editor.ini` is read as a fallback if the new file is absent.

### Thumbnail

After a capture, the result thumbnail offers open, open with, copy file or image, save for an unsaved capture, show in folder, delete when allowed, and close actions. An unsaved capture also gets a quick copy/save row, and a saved file can be dragged to other applications. Swipe right to close it; swipe down to delete it when allowed and restore the previous clipboard snapshot. Thumbnail timeout, position, size, opacity, border, and animation are configurable.

## Configuration

`niricapture-launch` reads one optional file once per capture:

```text
$XDG_CONFIG_HOME/niricapture/config.ini
```

When `XDG_CONFIG_HOME` is unset:

```text
~/.config/niricapture/config.ini
```

The file is a flat `key = value` INI with `#`/`;` comments and no sections. A complete commented example lives at [`examples/config.ini`](examples/config.ini). For testing, `NIRICAPTURE_CONFIG=/absolute/path/to/config.ini` overrides the path.

Supported keys:

| Key | Default | Notes |
| --- | --- | --- |
| `save` | `true` | Save the screenshot to `save_dir`. |
| `clipboard` | `true` | Copy to the Wayland clipboard. |
| `show_thumbnail` | `true` | Show the result thumbnail. |
| `screenshot_notification` | `true` | Notify after a successful save. |
| `confirm_before_capture` | `false` | Wait for Enter or the confirm button after releasing a region selection. Ignored with `--editor`. |
| `selection_guides` | `true` | Draw crosshair guide lines across the monitor while selecting a region. |
| `save_dir` | `$XDG_PICTURES_DIR/Screenshots` | Leading `~`, `$HOME` and `$XDG_*` are expanded. Empty is rejected. |
| `filename_template` | `Screenshot-%Y-%m-%d-%H%M%S.png` | `strftime` plus `{window_class}` / `{window_title}`. The extension is always replaced with `.png`. |
| `language` | `auto` | `auto`, `en`, `zh_CN`, `zh_TW`, `ja`, `de`, `fr`, `es`, `ko`; unknown values fall back to English. |
| `thumbnail_timeout_ms` | `5000` | `0` keeps the thumbnail open. |
| `thumbnail_monitor` | `active` | `active`, `primary`, `all`, or an output name. |
| `thumbnail_max_width` | `180` | Clamped to `48..1024`. |
| `thumbnail_max_height` | `120` | Clamped to `48..1024`. |
| `thumbnail_margin` | `24` | Clamped to `0..512`. |
| `thumbnail_rounding` | `0` | Clamped to `0..128`. |
| `thumbnail_opacity` | `100` | Clamped to `0..100`. |
| `thumbnail_border_size` | `0` | Clamped to `0..16`. |
| `thumbnail_position` | `bottom_right` | `top_left`, `top_right`, `bottom_left`, `bottom_right`. |
| `thumbnail_border_color` | empty | `#RRGGBB`, `#RRGGBBAA`, `rgba(RRGGBBAA)`, `0xAARRGGBB`; invalid uses the palette color. |
| `thumbnail_animation` | `true` | Animate thumbnail swipes. |
| `watermark` | empty | Raster image path (for example PNG/JPG), or built-in `activate-linux`, `hypercam2`, `hyprcam2`. Missing files or external `.svg` files warn at load and draw no watermark. |
| `watermark_position` | `central` | Nine positions; common aliases are accepted. |
| `watermark_width` | `20%` | Pixels or screenshot-width percent. |
| `watermark_offset` | `0 0` | X/Y offset in pixels or percent. |
| `notification_title_template` | `Screenshot captured` | `strftime` plus `{mode}`, `{window_class}`, `{window_title}`, `{filename}`, `{path}`. |
| `notification_body_template` | `Saved {filename} ({window_title})` | Same placeholders. |

| `ocr_mode` | `off` | `off`, `capture`, `text_layer`, `both`. |
| `ocr_engine` | `tesseract` | `tesseract`, `paddleocr`, `command`. |
| `ocr_languages` | `eng+chi_sim` | Languages passed to the engine. |
| `ocr_command` | empty | Command line for `ocr_engine = command`. |
| `ocr_output` | `text` | `text` or `json`, for `ocr_engine = command`. |
| `ocr_timeout` | `30` | Seconds, `1..86400`. |
| `ocr_api_url` | empty | PaddleOCR HTTP endpoint. Screenshot content is sent to this server. |
| `ocr_api_key` | empty | API key for that endpoint. Stored in plain text in the config file. |

Keys for options not exposed by the niri build (`include_cursor`, `notification_backend`, window and fusion options, HDR, recording, and scrolling capture) log a warning and are ignored; a bad config never stops a capture.

Config warnings go to:

```text
$XDG_STATE_HOME/niricapture/launcher.log
```

or, when `XDG_STATE_HOME` is unset:

```text
~/.local/state/niricapture/launcher.log
```

If any warning occurred, one summary desktop notification is shown after the UI exits. This uses `notify-send` from libnotify.

## OCR

The annotation editor includes a Live Text/OCR tool in `niricapture-ui`. OCR uses external programs (Tesseract, PaddleOCR CLI or HTTP API, or a custom command), and `niricapture-ocr` provides probe and cache maintenance commands. OCR is off by default. Turn it on with the `ocr_*` keys in `config.ini`, for example `ocr_mode = text_layer`. See [`docs/ocr.md`](docs/ocr.md) for engine setup, output formats, and tests.

## Development

Tests are optional and disabled by default:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Repository layout:

| Path | Contents |
| --- | --- |
| `src/` | `launcher`, `ui`, `ocr`, and `shared` code |
| `tests/` | Test sources and data |
| `cmake/`, `protocols/`, `resources/`, `scripts/` | Build modules, Wayland protocol, bundled resources, icon generator |
| `assets/`, `translations/`, `examples/` | Icons, UI translations, example configuration |
| `docs/` | [OCR](docs/ocr.md), [releasing](docs/releasing.md), [backlog](docs/todo.md), [code audit](docs/audit.md), changelog site |

`niricapture-launch` requires an absolute `$XDG_RUNTIME_DIR` and writes the capture artifact and `session.json` under `$XDG_RUNTIME_DIR/niricapture-$UID` with owner-only permissions. The UI may keep other short-lived scratch files there too, or fall back to `/dev/shm/niricapture-$UID` and `/tmp/niricapture-$UID` when `$XDG_RUNTIME_DIR` is unavailable. Scratch files are owner-only.

## Maintainer

[@ourseraphiel](https://github.com/ourseraphiel) is the repository owner and maintainer. Responsibilities include issue and pull request triage, release preparation, manual review and testing, and compatibility updates for niri.

NiriCapture is developed with AI assistance and manually reviewed and tested by the maintainer. No bots or automated agents reply to issues or pull requests, commit code, review changes, or merge contributions in this repository; responses come from the maintainer.

## Adoption and usage

NiriCapture is early-stage. Prereleases with a prebuilt x86_64 archive and its checksum are on the [releases page](https://github.com/ourseraphiel/NiriCapture/releases); the archive uses the system libraries listed under [Requirements](#requirements). You can also build from source using the instructions above. No published package listings, documented downstream integrations, or public user reports were found. The project is seeking early users and feedback through [GitHub issues](https://github.com/ourseraphiel/NiriCapture/issues).

## Troubleshooting

- **Nothing captured**: confirm niri supports `wlr-screencopy`, `niri msg --json focused-output` reports an output, and `WAYLAND_DISPLAY` points at the running niri session.
- **Clipboard does not work**: install `wl-clipboard` and make sure `wl-copy` is on `PATH`.
- **No notifications**: install `libnotify` and check that a notification daemon is running.
- **Config seems ignored**: look for warnings in `$XDG_STATE_HOME/niricapture/launcher.log` (or `~/.local/state/niricapture/launcher.log`); invalid values are ignored and the defaults are kept.
- **UI cannot open a layer shell**: make sure LayerShellQt is installed and the Qt Wayland platform plugin is in use.

## Attribution and license

NiriCapture is a fork of [HyprCapture](https://github.com/gfhdhytghd/HyprCapture) by gfhdhytghd and HyprCapture contributors; the fork retains the upstream commit history. The original HyprCapture documentation is available in the upstream repository.

The screenshot annotation interface is inspired by [Omarchy Screenshot](https://github.com/manateelazycat/omarchy-screenshot) by Andy Stewart, particularly its compact grouped toolbar, color palette, and light/dark appearance. Omarchy Screenshot is licensed under GPL-3.0-only.

This project is licensed under the GNU General Public License v3.0. See [`LICENSE`](LICENSE).
