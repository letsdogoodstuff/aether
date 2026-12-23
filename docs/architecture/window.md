# Window

Code: `engine/window`. `aether_window` has windows and input on SDL3; `aether_viewer` shows a `LiveScene` in one. Numbers are
measured on the Mac mini M4 (macOS 26.6.1) in a release build with the village scene, 1920x1080 drawn and shown.

## Starting

```
aether run --project DIR --scene village.scene --size 1920x1080
```

`--display N` picks a display (0 is the main one), `--fullscreen` fills it, `--no-focus` leaves the keyboard with the program that
has it, `--max-fps N` limits the rate, `--no-even-pace` never holds pictures back (see Pace), `--headless` opens no window. After a
run that ended with unsaved changes, `--discard-recovery` drops them. The command server runs as without a window, so the CLI and
MCP work on the same scene.

| Input | Effect |
|---|---|
| Right mouse button held, mouse moved | look around |
| W A S D, E and Q | fly along and across the view, up and down; Shift is four times as fast |
| Wheel while the right button is held | speed |
| Gamepad | left stick moves, right stick looks, triggers go down and up |
| F, Home | full screen, back to the scene's camera |
| M, upper gamepad button | switches between the fast and radiance modes, as `render.settings` does for everybody |

Flying moves only the window's view, never the scene's camera entity. The title shows frame rate, frame time, GPU time, render
mode, and the size drawn and shown. The rate comes from the times at which the display showed pictures, where it reports them,
and else from when they were begun; `window.status` says which.

## Commands

- `window.status`: size, display, camera, rate and what holds it back, latency, whether it is idle.
- `window.set`: size, full screen, display, camera, `max_fps`, `even_pace`.
- `window.record`: the window's own pictures as an MP4 file (hardware encoder), in real time, with a JSON file beside it that has
  the measured rate, 1% low, percentiles, mode, sizes and settings. Each picture has the time at which the display showed it.
  Dropped pictures are left out and counted. `"video": false` only measures. It fails if the display asks for no picture for five
  seconds.

## Pace

A display shows a picture for whole refreshes. Pictures that need 13 ms at 100 Hz stay for one refresh and for two in turn, which
looks worse than two for each. So when they steadily need longer than one refresh, the window shows each for two, or three and so
on. It goes by the median of the last second, so a long picture does not change the pace. Held back, the same picture takes the
GPU longer (below), probably because its clock falls. So the window compares with what it measured right after slowing down, goes
back when it is clearly less, and otherwise tries after 15 s, then after twice as long each time, up to two minutes. Up to 5% over
a refresh is not held back: that is one late picture in twenty.

`max_fps` works the same way: the rate becomes the next whole fraction of the display's, so 50 gives 50 fps at 100 Hz and 30 at
60 Hz.

`--no-even-pace` and `window.set` with `"even_pace": false` switch this off. **Measure speed with it off.** While it holds pictures
back, the title says so with the rate that would be possible, `window.status` has `pacing`, and `window.record` has `pacing`, a
warning, and `needed_ms`: median, p95, p99 and longest. `possible_fps` comes from the time a picture needed, so held back it is
rather too low.

| 10 s each, 1920x1080 drawn and shown, 100 Hz, village | Rate, 1% low | For 1, 2, 3 refreshes | Needed: median, p99, longest | Begun to shown |
|---|---|---|---|---|
| radiance, even pace off | 75.5, 49.9 fps | 511, 245, 0 | 12.9, 16.8, 17.0 ms | 48.8 ms |
| radiance, even pace on | 50.0, 33.3 fps | 10, 480, 10 | 13.3, 21.1, 24.4 ms | 29.9 ms |
| fast, even pace off | 99.6, 74.8 fps | 994, 3, 0 | 9.7, 13.3, 14.3 ms | 30.0 ms |
| fast, even pace on: it fits, so nothing is held back | 99.3, 59.9 fps | 988, 6, 0 | 9.7, 13.4, 14.0 ms | 30.0 ms |

About 2 to 3% of the pictures held back still come one refresh late, and the next one makes up for it. The cause is other programs'
work on the GPU: a system trace of 341 pictures shows a terminal window that redraws itself, for up to 6.8 ms each time, during 55
of the 57 that took more than 2.5 ms longer, and during 56 of the 284 others.

## How it works

The window has the main thread, the engine and its server another. The engine publishes an immutable scene after each edit and
wakes the window, which draws while something changes or the picture still improves, and then sleeps. A frame waits for the
display first, and reads the input after that. Each window has an RHI device and a renderer of its own.

| Measured at ee9e3cc, without even pace | fast | radiance |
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
