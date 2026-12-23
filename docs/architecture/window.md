# Window

Code: `engine/window`. `aether_window` has windows and input on SDL3; `aether_viewer` shows a `LiveScene` in one. Numbers are
measured on the Mac mini M4 (macOS 26.6.1) in a release build with the village scene, 1920x1080 drawn and shown.

## Starting

```
aether run --project DIR --scene village.scene --size 1920x1080
```

`--display N` picks a display (0 is the main one), `--fullscreen` fills it, `--no-focus` leaves the keyboard with the program that
has it, `--headless` opens no window. After a run that ended with unsaved changes, `--discard-recovery` drops them. The command
server runs as without a window, so the CLI and MCP work on the same scene.

| Input | Effect |
|---|---|
| Right mouse button held, mouse moved | look around |
| W A S D, E and Q | fly along and across the view, up and down; Shift is four times as fast |
| Wheel while the right button is held | speed |
| Gamepad | left stick moves, right stick looks, triggers go down and up |
| F, Home | full screen, back to the scene's camera |

Flying moves only the window's view, never the scene's camera entity. The title shows frame rate, frame time, GPU time, render
mode, and the size drawn and shown. The rate comes from the times at which the display showed pictures, where it reports them,
and else from when they were begun; `window.status` says which.

## Commands

- `window.status`: size, display, camera, rate, latency, whether it is idle.
- `window.set`: size, full screen, display, camera.
- `window.record`: the window's own pictures as an MP4 file (hardware encoder), in real time, with a JSON file beside it that has
  the measured rate, 1% low, percentiles, mode, sizes and settings. Each picture has the time at which the display showed it.
  Dropped pictures are left out and counted. `"video": false` only measures.

## How it works

The window has the main thread, the engine and its server another. The engine publishes an immutable scene after each edit and
wakes the window, which draws while something changes or the picture still improves, and then sleeps. A frame waits for the
display first, and reads the input after that. Each window has an RHI device and a renderer of its own.

| Measured | fast | radiance |
|---|---|---|
| Rate over 60 s at 100 Hz, camera moving | 99.8 fps, 1% low 89.0 | 87.9 fps, 1% low 46.4 |
| Pictures that stayed for 1, 2, 3 refreshes | 5984, 7, 0 | 4555, 708, 8 |
| The same for 10 s while recording | 98.9 fps, 1% low 50.0 | 72.9 fps, 1% low 46.6 |
| Key event to display, median and 95% | 38.9 and 47.3 ms | 53.4 and 65.7 ms |

Idle for 10 s: at most 0.01 s of CPU time and no GPU time. From the start of the process to the first picture on the display: 146 to
394 ms in five starts, 592 ms in one right after a build. From an edit over MCP to the display: 68 ms when the window rested
before, about 39 ms while it draws; the command itself took under 1 ms. The system does not show the first pictures after a rest.
Key latency starts when SDL gets the event, so keyboard, driver and the pixels' own response come on top.

## Limits

- The renderer writes SDR only, so the window does too, though the swapchain can do HDR.
- No real gamepad was tried: the tests start at SDL's events. Dragging an edge was simulated the same way.
- Without HIDAPI, only gamepads that macOS itself supports work.
