# Audio

`engine/audio` (`aether_audio`): clips, a mixer of its own, the output to a device, and the sounds of a `scene::World`.
miniaudio only decodes and drives the device, so that the mixing below is ours to test.

## Scene

- `AudioSource`: `clip` (project path: wav, mp3, flac, ogg), `volume`, `pitch` (also speed), `loop`, `autoplay`, `spatial`,
  `min_distance`, `max_distance`, `restart`. It starts when a run first sees it (with `autoplay`), when `restart` changes, and
  when `clip` changes while it sounds or with `autoplay`. The other fields apply while it sounds.
- `AudioListener`: without one the camera listens (the active one, as for pictures).
- Spatial gain: `volume * min / clamp(distance, min, max)`, fading linearly to 0 over the last fifth before `max_distance`; then
  constant-power panning on the listener's right axis, the far ear never below a quarter of the near one. A stereo clip is mixed
  to mono. `spatial: false`: the clip as it is, times `volume`.
- `<project>/audio.json`: `{"master_volume": 1}`, read at the start of a run.

## Time and threads

- Voices keep their place in ticks (48 kHz, 800 frames a tick at 60 Hz), heard or not. At most 256 are mixed, the loudest; a
  one-off that loses its place is gone, a loop comes back at the right point.
- World thread: loads clips (whole, 16 bit, at their own rate; a minute of stereo is 11.5 MB at 48 kHz), works out gains at each
  tick, and runs `audio.capture` with a fresh mixer of its own, so the same ticks give the same file.
- Audio thread (only `aether run` with a window): the mixer, with no locks and no allocation. Commands reach it through a ring,
  voices that ended go back through another, and only then is a clip freed. Gains glide from tick to tick; stopping, removing,
  changing the clip and pausing fade over 5 ms. A limiter holds the sum below 0.98 (no look-ahead).
- The device is silent while paused, also during `sim.step`. It listens from the window's view when that was flown away from the
  scene, else as above; `audio.state` and `audio.capture` always use the scene's listener.

## Commands

`audio.play`, `audio.stop`, `audio.state`, `audio.capture` (`aether describe` has their arguments). `audio.capture` steps the
simulation, writes `.aether/captures/<name>.wav` and returns levels per 0.1 s and which voice was heard when, how loud and where.

## Missing

- Streaming: long music is held in memory whole (named in `problems` above 5 minutes, refused above 30).
- A file that changes on disk is read again at the next start of a sound, not under one that is playing.
- Resampling is linear, without a filter: high pitches and low-rate clips alias.
- Buses, effects, occlusion, Doppler, fades of music, `scene.validate` of clip paths.
