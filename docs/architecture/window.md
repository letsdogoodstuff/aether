# Window

Code: `engine/window`. `aether_window` has windows and input on SDL3; `aether_viewer` shows a `LiveScene` in one. Numbers are
measured on the Mac mini M4 (macOS 26.6.1) in a release build with the village scene, 1920x1080 drawn and shown.

## Starting

```
aether run --project DIR --scene village.scene --size 1920x1080
```

`--display N` picks a display (0 is the main one), `--fullscreen` fills it, `--no-focus` leaves the keyboard with the program that
has it, `--max-fps N` limits the rate, `--no-even-pace` never holds pictures back (see Pace), `--headless` opens no window. After a
run that ended with unsaved changes, `--discard-recovery` drops them. `--play` starts the game at once, `--mode fast|radiance`
sets the render mode, and `--mute` plays nothing (the null audio device). The command server runs as without a window, so the CLI and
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

- `window.status`: size, display, camera, rate and what holds it back, latency, whether it is idle, how far a recording is.
  `{"passes": 60}` measures the next 60 pictures and answers then with the median GPU time of every pass (`passes.passes_ms`, same
  names as `gpu.passes_ms` of `capture`), of the game as it runs. A window at rest draws for it. What a pass takes is exact while
  each picture is alone on the GPU: `window.set {"max_fps": 20}` first. Without the argument nothing is gathered.
- `window.set`: size, full screen, display, camera, `max_fps`, `even_pace`.
- `window.record`: the window's own pictures as an MP4 file, in real time (Apple's hardware encodes it, and on Windows the system's own software), with a JSON file beside it that has
  the measured rate, 1% low, percentiles, mode, sizes and settings. Each picture has the time at which the display showed it.
  Dropped pictures are left out and counted. The file has the engine's own sound of the ticks that ran meanwhile (audio.md);
  `"sound": false` leaves it out. `"video": false` only measures. It fails if the display asks for no picture for five
  seconds. The file is set up, written and finished on a thread of its own, and pictures go on meanwhile: the recording
  begins when its encoder is ready, `window.status` says `starting` until its first picture was shown, and the answer has
  `first_picture` with when that was. Only a recording with a camera of its own begins and ends with a cut.
- Longest frames and missed pictures count only without `sample` or another tool that looks into the running process: `sample`
  held all threads of the engine for up to 147 ms, in one run half a second before the model was placed whose hitch was to be
  found. With it, 11 windows of the same case had a longest frame of 20 to 150 ms, without it 5 windows 10 to 20 ms (M4, fast,
  1280x720, a model of 500,000 triangles placed). Where the time goes is a question for a run of its own.

## Videos on Windows

Media Foundation writes them, with the system's encoder in software: H.264 High without B-frames, and AAC. The libraries are looked
up when the first video is made, so the engine also starts on the N editions of Windows, which lack them: there a video is refused
with `capability_missing`. Windows leaves the colours out of the file, so the writer adds the entry `colr` afterwards. A finished
video whose name is taken by a file that is open in a player is kept beside it, and the error says where.

Measured on Windows 10 with 4 cores and 8 threads, one run each: a picture of 1920x1080 costs 21 to 23 ms of processor time, spread
over 8 to 9 threads, and the encoder 410 MB of memory. With 4 or 6 other threads always busy, 60 pictures a second kept up, with at
most 2 of the 8 pictures waiting that the window allows. 2560x1440 at 60 kept up beside 4 busy threads (47 to 60 ms, 640 MB), and
3840x2160 at 30 on a free machine (107 ms, 1.3 GB). Pictures smaller than 34x34 are refused. The encoder of the graphics card is not used.

## Pace

A display shows a picture for whole refreshes. Pictures that need 13 ms at 100 Hz stay for one refresh and for two in turn, which
looks worse than two for each. So when they steadily need longer than one refresh, the window shows each for two, or three and so
on. It goes by the median of the last second, so a long picture does not change the pace. Held back, the same picture takes the
GPU longer (below), probably because its clock falls. So the window compares with what it measured right after slowing down, goes
back when it is clearly less, and otherwise tries after 15 s, then after twice as long each time, up to two minutes. Up to 5% over
a refresh is not held back: that is one late picture in twenty.

`max_fps` works the same way: the rate becomes the next whole fraction of the display's, so 50 gives 50 fps at 100 Hz and 30 at
60 Hz.

A picture is shown at the third refresh after it is begun if the CPU and then the GPU are done with it two refreshes after it
was begun (or as many as each picture stays, where that is more), and else a whole number of refreshes later. Where some
pictures are done before such a time and others after it, one stays short and the next long, however well each of the two
alone fits the pace. So when more than one picture in twenty of the last second is done on either side of such a time, or
within a tenth of a refresh of it, the window has each image offered a frame earlier (`rhi::SwapchainDesc::frame_latency` 2),
which shows every picture that frame later: 10 ms at 100 Hz, 20 ms where each stays for two refreshes. It gives the frame
back after two seconds at the earliest, once no such time is within a fifth of a refresh of them. A frame that has to return
within half a minute of being given back is held twice as long as the time before, up to half a minute, so that a machine
which stays at the edge does not change the delay every few seconds. Pictures that are all late by the same come evenly, and
nothing is added for them. `window.status` and `window.record` have `pacing.frame_latency`, how long pictures take until the
GPU is done, and why the frame was added; `input_ms` includes it.

What the added frame costs a player, against the other two ways, in a 1280x720 window at 100 Hz: radiance with 48 lights,
15.2 ms of work a picture, release, Mac mini M4, one 4 s recording each with a key pressed or let go every 37 ms (2026-12-23;
other work moved much memory during that turn, so the GPU may have been slowed):

| Median, 95th percentile | Stayed 2 refreshes | Start of picture to display | Key to display |
|---|---|---|---|
| `--no-even-pace` | 62% | 58.9, 69.0 ms | 65.5, 77.7 ms |
| even pace, with the frame added | 89% | 50.0, 59.9 ms | 62.2, 75.5 ms |
| `max_fps` 50 without even pace: no frame added | 73% | 30.0, 40.0 ms | 40.8, 55.9 ms |

So here the even 50 answers no later than `--no-even-pace`, where pictures queue up, and 20 ms later than an uneven 50.

When the frame is given back, one picture that was drawn is not shown; the display's beat goes on. When it is added, one
picture stays a refresh longer.

Measured at 100 Hz without an added frame, work spread from 6 to 44 ms (release, Mac mini M4, 2026-12-23):

| Refreshes a picture | Done within | Shown after its start at refresh | Done later: at refresh |
|---|---|---|---|
| 1 | 20 ms | 3 | not measured |
| 2 (`max_fps` 50) | 20 ms | 3 | 4 up to 30 ms, then 5 |
| 3 (`max_fps` 34) | 30 ms | 4 | 5 |
| 4 (`max_fps` 25) | 40 ms | 5 | 6 |

At one refresh it was sometimes the fourth, for all pictures alike. In the strict test's scene a few pictures in a recording are
shown a refresh late and the next on time, although CPU and GPU were done well before; they come about every half second, and
their GPU time is some 2 ms longer, as with another program's redraw (assumed, not traced).

Open: with even pace off and work of more than a refresh, pictures queue up, and start to display is longer than with it (58.9
against 50.0 ms above).

Open: a title that has changed costs the thread that draws 2.5 to 4.3 ms every half second (release, Mac mini M4; without a
change under 0.2 ms). Cure: show the figures in the picture, or set the title less often; the rate stays readable somewhere. It is
not what makes single pictures late: they were as late with no title set.

`presentAtTime` and `presentAfterMinimumDuration` end the program with `CAMetalDisplayLink`, so a picture cannot be held for a
later refresh. The time constraint policy of audio threads did not move the drawing thread to a fast core.

`--no-even-pace` and `window.set` with `"even_pace": false` switch this off, the added frame of
latency too. **Measure speed with it off.** While it holds pictures
back, the title says so with the rate that would be possible, `window.status` has `pacing`, and `window.record` has `pacing`, a
warning, and `needed_ms`: median, p95, p99 and longest. `possible_fps` comes from the time a picture needed, so held back it is
rather too low.

The village in radiance mode, camera turning about its middle, 1920x1080 drawn and shown, release, Mac mini M4, 27GL850 at
100 Hz, code of 4ac05fa, 2026-12-23. Three recordings of 10 s each way, in turns. A virtual display for streaming was attached;
its server used no measurable CPU time, so nobody is taken to have been watching.

| Three recordings | even pace off | even pace on |
|---|---|---|
| Pictures a second | 64.1, 64.9, 65.1 | 49.9, 49.8, 49.9 |
| 1% low, pictures a second | 37.5, 40.0, 49.9 | 30.7, 26.6, 33.3 |
| Pictures that stayed two refreshes (the most common) | 54.6, 53.2, 53.6% | 96.6, 97.4, 95.6% |
| Start of a picture to the display, median and 95% | 58.7 and 59 ms | 49.9 and 50 ms |
| GPU time of a picture, median | 15.2 ms | 15.4 to 15.6 ms |

All of the table is measured. That the frame of latency was added with even pace on is inferred from the 50 ms (30 ms without it).
The trade at 100 Hz: an even picture is 50 a second, since 15.5 ms do not fit into 10 and only just into 20. Without the pace 64 a
second come, about half of them for one refresh and half for two, and 9 ms later. At 60 Hz the same GPU time would fit into one
refresh of 16.7 ms (arithmetic, not measured; the longest pictures, about 20 ms, would not).

Fast mode in the same scene, from an earlier revision:

| 10 s each, 1920x1080, 100 Hz, village | Rate, 1% low | For 1, 2, 3 refreshes | Needed: median, p99, longest | Begun to shown |
|---|---|---|---|---|
| fast, even pace off | 99.6, 74.8 fps | 994, 3, 0 | 9.7, 13.3, 14.3 ms | 30.0 ms |
| fast, even pace on: it fits, so nothing is held back | 99.3, 59.9 fps | 988, 6, 0 | 9.7, 13.4, 14.0 ms | 30.0 ms |

About 2 to 4% of the pictures held back still come one refresh late, and the next one makes up for it. The cause is other programs'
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
