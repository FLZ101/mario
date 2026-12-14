# WM Query Test Migration Ledger

This ledger inventories all 91 `tests/gui/*.test` fixtures. Existing GUI input,
frame-wait, and visual directives remain in use; `GUI-QUERY` and
`GUI-WAIT-QUERY` add semantic WM-state coverage to relevant fixtures. Four
fixtures have no GUI operation to perform.
Query checks are additive: they establish WM-owned state, while existing guest
markers/process checks continue to establish application behavior and existing
pixel checks continue to establish rendered output. A query is not treated as
proof that an application consumed input or completed a draw.

For `ready` entries, the query follows the fixture's own readiness marker where
one exists; the independent marker remains useful for distinguishing a mapped
window from an initialized app. `state` entries pair WM transitions with the
fixture's serial/file markers and pixel checks. `count` entries retain capacity
and lifecycle assertions without polling each item in large collections.

## Query Fixtures

| Fixture | WM state queried | Independent evidence retained |
| --- | --- | --- |
| `default-appearance.test` | `Terminal` mapped and visible (`ready`) | Config checks and desktop screenshot crop |
| `desktop-appearance.test` | `Terminal` mapped and visible (`ready`) | Config/input markers and appearance pixels |
| `desktop-wallpaper.test` | `Terminal` mapped and visible (`ready`) | Wallpaper and configuration pixel checks |
| `fltk-demo.test` | `FLTK Input Demo` mapped and visible (`ready`) | Callback counters and interaction screenshots |
| `fltk-editor.test` | `FLTK Editor` mapped and visible (`ready`) | File contents, editor workflow markers, and screenshots |
| `fltk-filemanager.test` | `File Manager` window mapped and visible (`ready`) | Filesystem operation results and screenshots |
| `fltk-system-monitor.test` | Untitled system-monitor window mapped and visible (`ready`) | Process/model output and screenshots |
| `fltk-window.test` | `FLTK Window` mapped and visible (`ready`) | Widget callback markers and screenshot |
| `font-utf8-sample.test` | `Terminal` mapped and visible (`ready`) | Guest file check and text-rendering crop |
| `font-utf8-tmux.test` | `Terminal` mapped and visible (`ready`) | tmux readiness marker and text-rendering crop |
| `gui-cleanup.test` | Ordinary window count returns to zero (`count`) | PID/PTY/FD reclamation checks and screenshot |
| `gui-drawing-performance.test` | `Terminal` mapped and visible (`ready`) | Timing/output checks and drawing pixels |
| `gui-launcher-stacking.test` | `Terminal` mapped and visible (`ready`) | Launcher/taskbar stacking pixels and app marker |
| `gui-launcher.test` | Initial count zero; launched `Terminal` mapped and visible (`ready`) | Launcher action and screenshot |
| `gui-mp.test` | `Terminal` mapped and visible (`ready`) | Multiprocess PTY/resource assertions and screenshot |
| `gui-stress.test` | `Terminal` mapped and visible (`ready`) | Guest stress/resource markers and geometry pixels |
| `imageviewer-bmp.test` | `Image Viewer` mapped and visible (`ready`) | BMP loading, zoom, and image pixels |
| `imageviewer-png.test` | `Image Viewer` mapped and visible (`ready`) | PNG loading and alpha-composition pixels |
| `terminal-apps.test` | `Terminal` mapped and visible (`ready`) | App output/input assertions and screenshots |
| `terminal-client.test` | `Terminal` mapped and visible (`ready`) | Process readiness and terminal rendering |
| `terminal-config.test` | `Terminal` mapped and visible (`ready`) | Config parsing and terminal pixel assertions |
| `terminal-cursor.test` | `Terminal` mapped and visible (`ready`) | Cursor rendering and guest terminal state |
| `terminal-damage.test` | `Terminal` mapped and visible (`ready`) | Incremental-rendering comparison and terminal pixels |
| `terminal-input.test` | `Terminal` mapped and visible (`ready`) | PTY input/output marker and terminal screenshot |
| `terminal-keys.test` | `Terminal` mapped and visible (`ready`) | Guest key bytes and terminal checks |
| `terminal-launcher-log-flood.test` | `Terminal` mapped and visible (`ready`) | Flood completion, log-space, and process checks |
| `terminal-opacity.test` | One then two ordinary windows (`count`) | Underlay/opacity pixel assertions |
| `terminal-pty.test` | `Terminal` mapped and visible (`ready`) | Child exit status and PTY output |
| `terminal-render.test` | `Terminal` mapped and visible (`ready`) | Text/cursor/attribute pixel checks |
| `terminal-resize.test` | `Terminal` mapped and visible (`ready`) | `TIOCSWINSZ` and PTY resize assertions |
| `terminal-title-rgb.test` | Initial count one; `RGB title` mapped and visible (`ready`) | OSC title, RGB output, and pixel checks |
| `terminal-tmux-apps.test` | `Terminal` mapped and visible (`ready`) | tmux app output and screenshots |
| `terminal-tmux-fullscreen.test` | `Terminal` mapped and visible (`ready`) | tmux/Vim markers and fullscreen rendering |
| `terminal-tmux.test` | `Terminal` mapped and visible (`ready`) | tmux input/output and terminal pixels |
| `terminal-upload-window.test` | `Terminal` mapped and visible (`ready`) | Upload completion and window rendering |
| `terminal-vim-cursor.test` | One ordinary window (`count`) | Vim cursor markers and rendered cursor checks |
| `terminal-vim-scroll.test` | One ordinary window (`count`) | Vim scroll/input markers and screenshot |
| `terminal-wheel.test` | `Terminal` mapped and visible (`ready`) | Wheel-driven terminal state and screenshot |
| `vim-utf8-zwj.test` | One ordinary window (`count`) | Vim readiness and UTF-8/ZWJ rendered output |
| `vim-vbe-startup.test` | `Terminal` mapped and visible (`ready`) | Startup markers and VBE/terminal pixels |
| `wm-absolute-pointer.test` | Blank-labelled fullscreen target mode/geometry and cursor at interior and screen edges (`state`) | Absolute hit-testing, client-observed clicks, and pixels |
| `wm-autostart.test` | Screen dimensions (`screen`) | Dormant-to-graphics transition and desktop pixels |
| `wm-capacity-stress.test` | 17 ordinary windows at both capacity phases (`count`) | Terminal lifecycle, PTY/FD baselines, fullscreen pixels |
| `wm-chrome.test` | Untitled window focus, visibility, minimized/restored and maximized/restored state (`state`) | Chrome/taskbar hit-testing and pixels |
| `wm-client.test` | One surviving ordinary window after the sibling client disconnects (`count`) | Protocol rejection/recovery markers and framebuffer pixels |
| `wm-cursors.test` | Global cursor position and resize-horizontal shape (`state`) | Cursor sprite and all resize-edge/corner pixel checks |
| `wm-damage.test` | `Terminal` mapped and visible (`ready`) | Damage-generation markers and screenshot |
| `wm-diagnostics.test` | `Welcome` and `Display` diagnostic windows mapped and visible (`count`, `state`) | Diagnostic-client/background rendering pixels |
| `wm-fullscreen.test` | Uniquely blank-labelled target/sibling focus; pending and committed fullscreen geometry; restore; final cleanup (`state`) | Configure/commit markers, edge input, and full/restored screenshots |
| `wm-interact.test` | Untitled window initial and dragged geometry (`state`) | Drag/resize/close protocol markers and pixels |
| `wm-many-windows.test` | 1, 16, 42, then 298 ordinary windows (`count`) | Representative taskbar pages, terminal input, and screenshots |
| `wm-motion-batch.test` | `Terminal` mapped and visible (`ready`) | Motion batching markers and cursor/render checks |
| `wm-occlusion.test` | Three uniquely blank-labelled windows' visibility, movement, disappearance, and revealed target (`state`) | Partial-update protocol markers and overlap pixels |
| `wm-pinyin-ime-clamp.test` | One ordinary window (`count`) | Candidate-clamp input/result markers and screenshot |
| `wm-pinyin-ime-clients.test` | `Terminal` mapped and visible (`ready`) | FLTK/terminal IME commits and guest-observed values |
| `wm-pinyin-ime-config.test` | One ordinary window (`count`) | Config-driven IME behavior and commit markers |
| `wm-pinyin-ime-disabled.test` | One ordinary window (`count`) | Disabled-IME input behavior and markers |
| `wm-pinyin-ime-indicator.test` | Screen dimensions (`screen`) | Indicator state and screenshot |
| `wm-pinyin-ime-terminal-blink.test` | `Terminal` mapped and visible (`ready`) | Blink/input state and terminal pixels |
| `wm-pinyin-ime-tmux-vim.test` | One ordinary window (`count`) | Vim/tmux readiness and IME result markers |
| `wm-pinyin-ime-tmux.test` | `Terminal` mapped and visible (`ready`) | tmux IME input/result markers |
| `wm-pinyin-ime-vim.test` | One ordinary window (`count`) | Vim IME input/result markers and screenshot |
| `wm-pinyin-ime.test` | One then two ordinary windows (`count`) | Input/reset/resource assertions and IME pixels |
| `wm-protocol-client.test` | Zero, one, then zero ordinary windows (`count`) | Surface commit/recovery and close markers/pixels |
| `wm-query.test` | Terminal readiness/focus, screen size, and terminal disappearance (`state`) | Process exit/reap marker and screenshot |
| `wm-recovery.test` | One ordinary window (`count`) | Recovery protocol markers and pixels |
| `wm-resize.test` | Untitled window initial and resized geometry (`state`) | Configure acknowledgements and resize pixels |
| `wm-shell.test` | Exactly the `Welcome` and `Display` diagnostic windows (`count`, `state`) | Shell/seat startup and desktop visual checks |
| `wm-stack.test` | Uniquely blank-labelled windows' stack order, focus, and visibility before/after raise (`state`) | Focus-event marker and overlap pixels |
| `wm-startup.test` | Screen dimensions (`screen`) | Seat ownership, VT transition, and desktop screenshot |
| `wm-surface-budget.test` | `Terminal` mapped and visible (`ready`) | Surface/PTY budget and cleanup markers |
| `wm-surface-patch.test` | One ordinary window (`count`) | Patch/full-frame protocol results and pixels |
| `wm-taskbar.test` | Two ordinary windows (`count`) | Taskbar paging, activation, and pixel checks |
| `wm-title-state.test` | `Terminal` mapped and visible (`ready`) | Title-bar/taskbar state hit-testing and pixels |
| `wm-window-lifecycle.test` | 40 ordinary windows through mutation and teardown (`count`) | Reconnect/sibling/serial checks and representative pixels |
| `wm-window-state.test` | Untitled window focus, minimize/restore, maximize/restore (`state`) | Client state acknowledgements and pixels |

## Deliberate Query Exceptions

| Fixture | Why a live WM object query is not applicable | Existing oracle retained |
| --- | --- | --- |
| `fb-console-state.test` | Tests framebuffer foreground transition state, not a WM object | Device poll state and VT transition markers |
| `fb-flush-batch.test` | Exercises framebuffer/UI surface flush batching without an ordinary app window | Library return values and framebuffer pixels |
| `fb-positional.test` | Tests positional framebuffer I/O and file offsets | Device output and row/pixel checks |
| `fb-transition-race.test` | Rebuilds the kernel to test a framebuffer transition race | Kernel self-test markers and console pixels |
| `fb-tty.test` | Tests framebuffer-backed text-console rendering | TTY contents and screenshot |
| `fb-write-chunks.test` | Tests kernel framebuffer write chunking | Driver markers and framebuffer output |
| `fb-write-generation.test` | Tests framebuffer generation handling during kernel boot | Kernel self-test result |
| `fb.test` | Tests raw framebuffer device metadata and writes | Device metadata and direct pixel checks |
| `fbcon-start-failure.test` | Expects the WM-independent framebuffer console worker to fail-stop | Expected kernel halt/assertion |
| `gui-console.test` | Tests graphics-seat ownership and foreground console switching | Device ownership, VT contents, and screenshots |
| `gui-input.test` | Tests the raw GUI input endpoint and kernel event filtering | Input ABI event markers |
| `gui-seat-lifetime.test` | Tests framebuffer/GUI open-file-description lifetime, not window management | Fork/dup/close and VT transition assertions |
| `psaux.test` | Tests raw PS/2 mouse device events | Device event values and serial checks |
| `serial-wait-file.test` | Tests the GUI runner's guest-file wait directive | Guest-created file marker |
| `wait-frame.test` | Tests the GUI runner's frame-counter wait directive | Frame-counter replacement value |

The 76 query fixtures above cover the live-WM phases in this inventory. The 15
exceptions are limited to raw device/console behavior, runner infrastructure,
or the surface-flush fixture, which does not create an ordinary WM-managed
window. Mixed device tests remain at the device/console layer during the phase
under test; no query is issued merely because a WM process happens to be
present.
