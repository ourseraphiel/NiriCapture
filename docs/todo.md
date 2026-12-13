# NiriCapture work backlog

This is the maintained backlog. The old root `todo.md` held three unowned one-line notes; they now live here with a status, an owner, and an order.

Owner: maintainer unless a row says otherwise. Status values: planned, in progress, blocked, done. The order is the intended review order, not a release promise.

| Order | Item | Status | Owner | Scope and next step |
| --- | --- | --- | --- | --- |
| 1 | Port to Lua | planned | maintainer | UNKNOWN: the original note does not say whether this means a Lua configuration API for the Hyprland plugin or a Lua scripting interface for NiriCapture. Clarify before estimating. |
| 2 | Make it work with screenland | planned | maintainer | UNKNOWN: clarify which screenland project is meant and what "work" covers (capture backend, output handling, or overlays). No code exists for this yet. |
| 3 | Satty post-processing mode | planned | maintainer | Add a mode that sends the selected capture to [satty](https://github.com/gabm/satty) and shows the result in the overlay. This needs the satty invocation, exit and cancel handling, and the normal save and clipboard flow. Do not stub it. |

## Not planned for the niri port

Everything that only works on Hyprland is being stripped from this fork; `pre-strip` and git history remain the backup. The Hyprland plugin (including the `window_stream` frame decoder; `src/plugin/` is gone), the `hyprcapture-shot` CLI and result channel, the Hyprland notification backend, the session-lock channel, hymission input suppression, all remaining `hyprctl` call sites, video/animation recording (UI, request handling, audio helper, AEC, transcode), HDR output (backdrop libraries, HEIC/gain-map encoding, SDR/HDR toggle; output is PNG only), scrolling capture (controller, stitcher, motion/pacing/input queue), and OpenCV have been removed. Still being removed in follow-up stages:

- Window capture
