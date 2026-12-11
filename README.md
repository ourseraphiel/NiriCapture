# NiriCapture

Screenshot capture and annotation for the [niri](https://github.com/YaLTeR/niri) Wayland compositor.

NiriCapture is a fork of [HyprCapture](https://github.com/gfhdhytghd/HyprCapture) adapted from Hyprland to niri. The original project and its authors (gfhdhytghd and HyprCapture contributors) are credited here. This is a hobby project maintained in spare time.

The niri build uses two binaries:

- `niricapture-launch` freezes the focused output with `wlr-screencopy`, writes a private session file, and starts the UI.
- `hyprcapture-ui` provides the selection overlay, annotation editor, output rendering, clipboard integration, and result thumbnail.

There is no daemon and no Hyprland dependency in the niri build.

## AI-written code and project automation

Most of this code is AI-written ("vibe coded") and is reviewed and tested manually by the maintainer. Treat it as hobby software: it may contain bugs, and it comes with no warranty.

There are **no agentic replies or automated replies** in this repository. No bot triages issues or pull requests, and no automated agent commits, reviews, or merges changes. Any reply you get on an issue or pull request comes from the maintainer, possibly after a delay.

## Features

- Fullscreen and region capture of the focused output
- Immediate frozen desktop image behind the selection overlay
- Annotation editor with selection, rectangles (outlined, filled, rounded), ellipses, arrows, lines, pen, highlighter, text, numbered markers, mosaic, and spotlight
- Undo/redo, preset and custom colors, stroke width, and light/dark toolbar themes
- Save-to-file and Wayland clipboard output, with `wl-copy` when available and a Qt clipboard fallback
- Result thumbnail with open, copy, show in folder, delete, and close actions, plus swipe gestures
- Image watermarks from PNG/JPG files or built-in presets
- OCR in the editor: Tesseract, PaddleOCR CLI/HTTP API, or any custom command
- UI translations for English, Simplified and Traditional Chinese, Japanese, German, French, Spanish, and Korean
- Optional launcher configuration file

Not supported on niri yet: window capture, video/animation recording, HDR output, and scrolling screenshots. The launcher marks recording unavailable, so the overlay hides the Record control, and it keeps HDR controls hidden and cursor capture off.

## Requirements

Build dependencies:

- CMake 3.19 or newer, `pkg-config`, and a C++23-capable compiler
- Qt 6: Core, Gui, Widgets, Svg, DBus, Network
- LayerShellQt (`layer-shell-qt`)
- nlohmann-json
- OpenSSL libcrypto and ICU
- Wayland client, Wayland protocols, and `wayland-scanner`
- GLib/GIO, libpulse, and libpipewire development files
- FFmpeg libraries (`libavformat`, `libavcodec`, `libavutil`, `libswresample`) and FFTW3
- OpenCV: built from pinned sources by default; pass `-DHYPRCAPTURE_USE_SYSTEM_OPENCV=ON` to use a system OpenCV

Runtime dependencies:

- `niri` with `wlr-screencopy` support
- `wl-clipboard` (`wl-copy`) for clipboard output
- `libnotify` (`notify-send`) for screenshot notifications and launcher config warnings
- A desktop notification service if you want notifications to appear

On Arch Linux, the build system lists the corresponding packages when a dependency is missing. A typical starting point is:

```sh
sudo pacman -S --needed cmake pkgconf gcc qt6-base qt6-svg layer-shell-qt \
  nlohmann-json glib2 libpulse libpipewire ffmpeg fftw icu openssl \
  wayland wayland-protocols
```

## Build and install

The niri build does not use the Hyprland compositor plugin, and the plugin is off by default. The plugin sources stay in the tree so the fork can keep merging upstream changes; build them only with `-DNIRICAPTURE_BUILD_PLUGIN=ON`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$HOME/.local"
```

This installs `niricapture-launch`, `hyprcapture-ui`, and the helper binaries into `~/.local/bin`. `niricapture-launch` looks for `hyprcapture-ui` next to itself, so both must be installed together.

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

- **Region**: drag a rectangle, then release or press Enter.
- **Fullscreen**: press Enter, or click the Fullscreen mode button, to capture the focused output.
- **Cancel**: press Esc, right-click, or click the cancel button.
- The toolbar is anchored near the bottom of the screen and only shows controls relevant to the active mode.
- By default the fusion toolbar keeps the Fullscreen action and lets you drag anywhere to select a region.

### Annotation editor

Run with `--editor`, or use the editor controls after a selection. The editor shows the rendered screenshot with the configured window background, cursor, and watermark options. Annotations use native image coordinates, so exported edits keep their position at the original capture resolution.

The toolbar provides selection and movement, outlined or filled rectangles (including rounded corners) and ellipses, straight/curved/double-headed arrows, lines, pen, highlighter, multiline text, numbered markers, opaque mosaic, and elliptical spotlight. It also includes undo/redo, preset or custom colors, stroke width, and light/dark toolbar themes.

Text entry stays in a visible box inside the capture overlay. Drag the box or its border to move it, and drag a corner or edge handle to resize it. Enter inserts a new line, Ctrl + Enter confirms, and Esc cancels the text edit.

Use the wheel to zoom around the cursor, Space + left drag or middle drag to pan, and Ctrl + 0 to fit the image. Ctrl + Z undoes; Ctrl + Shift + Z or Ctrl + Y redoes. Q opens the color palette. P or Ctrl + P pins the image. **✓** or Enter confirms and continues through the normal save/clipboard flow; **×** cancels without output.

Tool shortcuts: V selection, R rectangle, E ellipse, A arrow, W line, D pen, H highlighter, T text, B numbered marker, G mosaic, Shift + B spotlight, and Shift + D filled rectangle. Color, stroke width, and toolbar theme are remembered in `~/.config/hyprcapture/editor.ini`.

### Thumbnail

After a capture, the result thumbnail offers open, copy, show in folder, delete, and close actions. Swipe right to close it; swipe down to delete it and restore the previous clipboard snapshot. Thumbnail timeout, position, size, opacity, border, and animation are configurable.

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
| `watermark` | empty | PNG/JPG path or built-in `activate-linux`, `hypercam2`, `hyprcam2`. Missing files warn at load. |
| `watermark_position` | `central` | Nine positions; common aliases are accepted. |
| `watermark_width` | `20%` | Pixels or screenshot-width percent. |
| `watermark_offset` | `0 0` | X/Y offset in pixels or percent. |
| `notification_title_template` | `Screenshot captured` | `strftime` plus `{mode}`, `{window_class}`, `{window_title}`, `{filename}`, `{path}`. |
| `notification_body_template` | `Saved {filename} ({window_title})` | Same placeholders. |

`include_cursor`, `remember_settings` and `notification_backend` are not exposed by the niri launcher and stay fixed (`false`, `false`, `system`). HDR, recording and scrolling-capture keys are not supported on niri. Setting any of these keys logs a warning and is ignored; a bad config never stops a capture.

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

The annotation editor can run OCR on the captured image. Configure it through the `ocr-*` command-line options passed to `hyprcapture-ui` (PaddleOCR HTTP API, external engine, languages, timeout, and output format), then use the OCR control in the editor. See [`docs/ocr.md`](docs/ocr.md) for engine setup and examples.

## Development

Tests are optional and disabled by default:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

The maintained backlog is in [`docs/todo.md`](docs/todo.md).

`niricapture-launch` requires an absolute `$XDG_RUNTIME_DIR` and writes the capture artifact and `session.json` under `$XDG_RUNTIME_DIR/hyprcapture-$UID` with owner-only permissions. The UI may keep other short-lived scratch files there too, or fall back to `/dev/shm/hyprcapture-$UID` and `/tmp/hyprcapture-$UID` when `$XDG_RUNTIME_DIR` is unavailable. Scratch files are owner-only.

## Troubleshooting

- **Nothing captured**: confirm niri supports `wlr-screencopy` and that `WAYLAND_DISPLAY` points at the running niri session.
- **Clipboard does not work**: install `wl-clipboard` and make sure `wl-copy` is on `PATH`.
- **No notifications**: install `libnotify` and check that a notification daemon is running.
- **Config seems ignored**: look for warnings in `~/.local/state/niricapture/launcher.log`; invalid values are ignored and the defaults are kept.
- **UI cannot open a layer shell**: make sure LayerShellQt is installed and the Qt Wayland platform plugin is in use.

## Attribution and license

NiriCapture is a fork of [HyprCapture](https://github.com/gfhdhytghd/HyprCapture) by gfhdhytghd and HyprCapture contributors. The original HyprCapture documentation is available in the upstream repository.

The screenshot annotation interface is inspired by [Omarchy Screenshot](https://github.com/manateelazycat/omarchy-screenshot) by Andy Stewart, particularly its compact grouped toolbar, color palette, and light/dark appearance. Omarchy Screenshot is licensed under GPL-3.0-only.

This project is licensed under the GNU General Public License v3.0. See [`LICENSE`](LICENSE).
