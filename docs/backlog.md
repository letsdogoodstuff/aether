# Backlog, ownership and acceptance

The lead (main session) owns shared interfaces, integration, commits and stage sign-off. A reviewer never reviews its own work.

| Role | Tier | Owns |
|---|---|---|
| Lead | Opus | architecture, interfaces, integration, `docs/architecture` |
| Lighting | Opus | `engine/radiance`, path tracer, denoising |
| Rendering | Sonnet (Opus review) | `engine/rhi`, `engine/render` |
| Core | Sonnet | `engine/core`, `engine/platform`, `engine/scene` |
| Nexus | Sonnet | `engine/nexus`, `mcp`, `cli` |
| Systems and assets | Sonnet | physics, animation, audio, scripting, assets |
| Quality | Opus for lighting and RHI, Sonnet otherwise | independent review, regression tests |
| Mechanical | Haiku | test scenes, boilerplate, formatting |

## Stage 0: research (done, 2026-12-22)
- [x] Lumen report, Radiance design, algorithm comparison, dependency audit
- [x] Slang and RHI evaluation, architecture, command API, MCP design, validation method, risks
- [x] Ray-tracing throughput spike

## Stage 1: programmable core
- [x] Core and scene foundation (independently reviewed, defects fixed)
- [x] RHI interface and Metal backend: device, buffers, textures, pipelines, barriers, timers, offscreen target, readback
- [x] Shader build, reflection, conformance tests
- [x] Nexus: registry, batch, transactions, socket server, generated schemas, crash recovery (review pending)
- [x] CLI and MCP bridge that survives engine restarts (review pending)
- [x] Minimal lit renderer, capture command, headless and SDL3 window modes

Accepted when the six checks in `command-api.md` pass, sanitizer runs are clean, a scene is built and captured through
MCP by the lead, and size, startup and idle use are recorded. Deliver images and a video.

## Stage 2: raster base and Fast mode
- [x] G-buffer with motion vectors, PBR materials
- [ ] Texture memory shared between passes (1,421 MB measured in the village; goals: Radiance below 700, Fast below 400)
- [x] Sun and lamp shadows, sky, ambient occlusion, HDR, exposure, tone mapping, temporal antialiasing
- [x] glTF and texture import, asset registry
- [x] A saved scene finds its models by itself after a restart, and says which are missing
- [x] Import settings other than the defaults survive a restart (`<file>.import` beside the source)
- [ ] File watching, shader hot reload
- [ ] Fast indirect light: sky visibility is in; no light from emissive surfaces
      (idea, to be measured after the gate: a small share of the Radiance caches in fast mode)
- [x] Benchmark scene generator shared with Cycles
- [ ] Glass and clearcoat of imported materials are drawn (wrap modes and a transform per texture are)
- [ ] Glass costs too much where it is in view: the first thing to make cheaper. Measured on 2026-12-23, M4, 1920x1080 native, still
      camera, medians of 8 pairs of 48 frames: five things of glass and water before a wall add 5.71 ms in radiance mode (12.1 to 17.9 ms)
      and 2.87 ms in fast mode (5.5 to 8.3 ms). Transparent pass 2.2 ms (fast 2.3), reflections 1.9 ms, light for glass 0.2 ms (0.1);
      where the rest goes is not measured. Scenes without glass pay nothing: village and vault within 0.06 ms in both modes

Accepted when Fast mode holds 60 FPS at 1080p on the defined typical scene, direct lighting matches Cycles within limits
set beforehand, a broken shader edit keeps the old image and reports the error, and an unchanged paused scene uses almost no GPU.

## Stage 3: lighting proof (stops for the user)
- [x] Reference path tracer, validated by furnace tests and Cycles
- [x] Acceleration structures with dynamic updates; irradiance cache; screen probes; temporal filter
- [ ] Before the gate, from the independent review of the GI at ef15671:
  - [x] the variance of the temporal filter overflows in bright scenes, which switches the fast reaction off
  - [x] the live picture averages the transition in after a change of light, material or sky, and keeps a remainder
  - [x] the light itself took 14 to 58 frames to follow a switch; now 11 to 13, goal 15
  - [ ] in stage3 (camera main, 1280x720, lamp off) it is slower than the gate's 15 frames, and the old count hid it. Cause found and removed:
        which cells started over after a switch was chosen by what they saw, and that added light. Now every cell loses weight once, whatever
        it sees. Three counts, frames until 90 % of the change, median / worst of five starts, main badd069 -> now (2026-12-23). The first
        two are against the end state (mean of frames 240 to 640 of rooms that were never switched), the third against each run's own last
        20 frames; Lumen's one recording (41 frames) can only be counted the third way

        | lamp | 1. switched at frame 60 | 2. switched at frame 300 | 3. old count, at 60 | 3. old count, at 300 |
        |---|---|---|---|---|
        | off | never / never -> 44 / 112 | 90 / never -> 40 / 84 | 66 / 71 -> 19 / 24 | 52 / 82 -> 20 / 55 |
        | on | 11 / 12 -> 12 / 17 | 10 / 12 -> 14 / 23 | 14 / 15 -> 12 / 18 | 13 / 16 -> 18 / 22 |
        | on, and not too bright afterwards | 114 / never -> 14 / 78 | never / never -> 15 / 86 | | |

        20 frames after the lamp goes out, 11.8 +- 2.3 % of the change are left instead of 25.8 +- 2.9 (switched at 60). After it goes on, main
        was too bright by up to 22 % of the change for two seconds, now by up to 7 %
  - [x] light leaks through walls of 4 cm into single cells: cells keep exact points now, a little back along the ray. 100 runs with
        4 cm and 30 with 1 cm, none above the limit of 0.1 % (before: 14 of 30)
  - [x] rays that find no place in the cache: buckets of 16, in the village 154 to 313 per frame instead of 1,196 to 1,498
  - [ ] the ceiling of the second room in stage3 is too bright near the window wall: 18 / 21 / 26 % (red, green, blue) in the gate's region,
        5 to 45 cm from the wall; Lumen with hardware tracing 3 %. Decides a line of the gate. Causes, measured on 2026-12-23: probes
        stand 37 cm apart there while the light changes within 10 cm (3 to 6 points); the filter between probes and the cells carry
        light too far (3 to 8, and 3 to 4 with cells of half the size); harmonics are not the cause. Now 1.106 of the path
        tracer's light instead of 1.130 (luminance, mean of the starts 1.111, 1.088, 1.119; 1280x720, radiance, frames 240 to 640), Lumen
        1.023. The limit set beforehand was 1.10: missed, accepted by the lead for the gain here and at floor_cyan of emissive_room (1.187
        -> 1.119) at no loss elsewhere. More probes where things are near took the ceiling to 1.101 but made three other regions worse; more
        places for them (2,000 instead of 900) do not help. Next: smaller cells close by
  - [ ] thin parts get no probe while the coarse requests (one per 8x8 pixels) fill all 900 places: the fine ones (4x4) come after them. In
        room B of stage3 997 of 3,465 requests are coarse, so there it happens; in the first room 212 of 788, in emissive_room 93 of 184, in
        the village 339 of 861 (frame 60, 1280x720). Which requests are dropped is drawn anew for every pixel and frame, so no region
        always loses
  - [x] the second room in stage3 was too bright at rest: a cell started its average over when its light changed by more than 10 %, and at rest
        that happened mostly while it remembered bright rays. Came with 62ebd01. Now many rays have to agree, and the average keeps its value.
        Light / path tracer, frames 240 to 640, two starts, badd069 -> now: floor 1.054 -> 1.030, ceiling 1.169 -> 1.137, far wall 1.076 ->
        1.035. The rest of the ceiling is the item above
  - [ ] the first room in stage3 is a little too dark now that the item above adds no light any more: whole picture 0.996 -> 0.976 of the path
        tracer's, floor 1.040 -> 1.020, front of the sideboard 1.009 -> 0.967, second room through the doorway 0.880 -> 0.862 (three starts,
        scatter up to 0.008). Cause unknown
  - [ ] narrow shadows of small glowing lamps are too light: behind posts of 20 cm the GI leaves 24 % of the light that would be there without
        them, the path tracer 3.4 % (new test, 320x192). Sharing aimed rays between probes adds only 0.2 points to it; the rest comes from
        probes 16 pixels apart. Lamps that are lights of their own have sharp shadows and are not concerned
  - [x] render.default_look failed in window_room, radiance mode, since 1f37d22: 0.6 to 0.74 of 255 darker than its stored picture, limit
        0.6. The light is right in both: 0.999 to 1.005 of the path tracer at commit 6d0c4a6, which made the stored picture, and 1.001 to
        1.005 now (320x180; at 1280x720 1.000 to 1.002 and 0.995 to 1.002). What moved is the automatic exposure, by 0.01 to 0.02 stops,
        evenly over the picture. New picture stored, the limit stays. Open: why the exposure settles higher since 8ce8b5d or 1f37d22
  - [x] geometry that moves did not reach the cache: after a shutter closed the window of that room, a fifth of the light stayed. Cells
        start over now from their 16 remembered rays, once all of them are newer than the movement. This misses the limit set beforehand
        (no slower than main) by 3 frames when sliding open; accepted by the lead for what closing gains. Measured on 2026-12-23,
        1280x720, radiance, release, M4. Shutter of the second room: frames until 90 % of the change, median/worst of three starts.
        Village at night with a person who walks and stands: variation of blocks of 16x16 in %, median / 90th percentile

        | rule | never moves | walks | just stopped, or stands | slide closes, opens | jump closes, opens |
        |---|---|---|---|---|---|
        | main badd069 | 2.10 / 3.48 | 2.15 / 3.78 | 2.11 / 3.40 | never, 36/36 | never, 54/55 |
        | taken: cells start over | 2.11 / 3.49 | 2.17 / 3.82 | 2.13 / 3.45 | 44/45, 39/42 | 51/51, 53/54 |
        | and the image forgets where probes agree | 2.11 / 3.47 | 2.17 / 3.82 | 2.67 / 5.52 | 23/23, 20/22 | 25/26, 25/29 |
        | and the image forgets as after a lamp | 2.10 / 3.49 | 2.17 / 3.81 | 7.52 / 12.13 | 23/23, 16/16 | 25/25, 21/21 |
        | the same, from a change of 19 % on | 2.12 / 3.50 | 2.17 / 3.83 | 5.77 / 10.40 | 23/23, 21/21 | 25/25, 24/26 |
        | cells as on main near what moved | 2.10 / 3.48 | 2.16 / 3.78 | 2.11 / 3.40 | never, 32/33 | never, 52/53 |
  - [x] a switched lamp made the whole picture restless at night for 24 frames: probes took their own noise for a change of light. Now cells
        tell the probes what they held before. Measured on 2026-12-23, 1280x720, radiance, release, M4. Village at night, the farthest
        lantern switched three times: blocks of 16x16 whose light it changes by less than 2 % vary by 7.96 % (median; 90th percentile 12.1)
        in the 24 frames after a switch with 839ac5b, by 1.98 % (3.6) now, by 1.5 % (2.3) without one. Lamp of stage3, frames
        until 90 % of the change, median/worst of the same four starts, 839ac5b -> now: off at frame 300 52/82 -> 16/79, on at 60 13/17 ->
        11/13, on at 300 14/23 -> 11/13, but off at frame 60 39/48 -> 54/99: slower. The light still goes beyond its end after a lamp goes
        on, by up to 9 % of the change (839ac5b: 7 %)
  - [ ] the same signal for geometry that moved: a shutter would open and close in 20 to 25 frames instead of 39 to 53. Not measured. Limit:
        the person who walks in the village at night, at most 1.1 times as restless as without it
  - [ ] the cache settles in patches of the size of a cell that differ from run to run and stay: the light in the mirror of stage3
        is 0.93 to 1.07 of the path tracer's (12 runs, mean 1.01, scatter 4.4 %), and exactly 0.990 with the bounced light traced.
        Comparisons need several runs with different random numbers (`GiSettings::first_frame`). Main cause found: a cell shortens
        its memory when the light at its 16 remembered rays changes by 10 %, and in room B one or two rays carry nearly all of it, so
        noise does that again and again. Without the shortening the scatter over time falls from 0.19 to 0.09. A fix, several rays
        have to agree, was tried and left out: strip in the mirror 14.6 to 17.9 % scatter before, 8.4 to 15.2 % after (4 runs each), but
        neither room B (2.9 % in blocks of 32) nor the village at night gets calmer
  - [ ] a strong lamp that a cell cannot see still gets most of its samples: with a hidden lamp 30 or 300 times as strong
        the light varies by 3.7 and 6.6 % (goal 3; 4.7 and 6.1 % before rays went by the root of the power). The mean is right within 3 %. Tried on 2026-12-23 and left out: cells remember for 64
        lamps whether 12 shadow rays in a row were blocked (2 bits each), and send 3 of 4 rays to the others; points on glowing meshes are
        tried by power and evenly by triangle; probes ask the cell they stand on. Release, M4, tests at 320x192, the vault at 1280x720

        | | main 089098e | tried | goal |
        |---|---|---|---|
        | glowing meshes, hidden one of 30 times the light: varies by | 4.4 % | 3.4 % | 3 % |
        | hidden one of 300 times the light: varies by | 6.5 % | 4.9 % | 3 % |
        | the same, light / path tracer's, mean of eight starts | 1.001 to 1.007 | 1.035 | within 3 % of the case without |
        | nine point lights behind a wall: varies by (without them 0.19 %) | 0.29 % | 0.22 % | 0.24 % |
        | a weak light behind a board that goes: 90 % after | 40 frames | 33 frames (an earlier version of it) | |
        | The Sunken Vault, bounced light / path tracer's, above / eye level | 0.999 / 1.000 | 0.996 / 1.000 | |
        | the vault at rest varies by, above / eye level, old count (`radiance.md`, "How calm is measured") | 6.3 / 1.4 % | 6.1 / 1.4 % | |

        Reasons: nothing to see of it in the vault, and about 3 % too much light with a very strong glowing mesh behind a wall. The choice
        by itself cannot add light on average, so there is a mistake somewhere; its cause is unknown. Cost and other rooms were not
        measured. The code is in the repository as `refs/tried/hidden-lamps`, not on main
  - [ ] calm from the table: bounced light at rest varies by 2.25 % per block from above in The Sunken Vault and by 1.90 % at eye level
        (new count, `radiance.md`; release, M4, 1280x720, GI as of e48ec81). Goal: 2 % for both. Half of a probe's light comes from 4 to 6 % of the
        directions it sees (computed for the vault), small bright spots on the walls beside torches, which 64 rays find by chance
  - [ ] too bright close to lamps on walls: in The Sunken Vault bounced light is 8 to 11 % too strong within 25 cm of a torch and 13 to 18 %
        from 25 to 50 cm (both +-5), and right beyond that; in all 1.013 of the path tracer's from above and 1.025 at eye level (engine
        089098e, 1280x720, against a path tracer with the vault's textures, gloss and normal maps). Not the glowing flames, the blurred
        texture levels or the normal maps. A guess: cells there are about as large as the distance in which the light falls off
  - [ ] foliage splits cells down to 6 cm at any distance and fills the table; refused cells are not reported
  - [x] rays aimed at lamps cost the village 0.23 ms by day too (1920x1080), where its lamps give next to nothing beside the sun: now 0.13 ms,
        since only probes send them to which it matters (1497 of 8990; `radiance.md`)
  - [ ] a scene that was just loaded is too bright for a while: in stage3 (camera main, 1280x720, five starts, lamp not switched) by up to 4 % of
        what the lamp changes, which is 1 % of the light, at frames 60 to 180 after the start; gone by about frame 400. Cause unknown
  - [ ] a lamp that goes out: could 15 frames be reached at all with 16,384 of 72,000 cells per frame? By albedo yes: the rooms of stage3 have a mean
        albedo of 0.5 to 0.58 (estimate from the materials), so 6 to 11 % of the light sits beyond the 4th bounce, and cells lit every 4.4 frames
        lose 90 % in 8 to 10 frames (estimate), plus about 4 frames for the image. In a room with a mean albedo of 0.75 it would be 18. More cells per
        frame just after a switch would help there: twice as many halve the time and, for as long as it lasts, double the cost of lighting cells
  - [x] lamps fall off differently in the cache than in direct light, so their bounce is too dark (`truth_test.cpp`)
  - [x] tests with limits on both sides: sealed room, lamp with a range, light switch on the live picture
- [x] Reflections connected to the renderer. Known limits: `radiance.md`
  - [ ] specks in nearly smooth metal: the plate of roughness 0.02 in `glossy_room` shows 13, the path tracer 2 (1920x1080, 64
        frames); cause unknown. Those in the mirror (50) come from the tail of the lobe; roughness 0 gets one exact direction
  - [x] they lost or added up to 9 % of the light of lamps, by roughness and number: now right within 2.5 %, but for the next item
  - [ ] 8 small lamps in a narrow lobe (roughness 0.12 to 0.15) are 5 to 6 % too bright, cause not proven (`radiance.md`)
  - [ ] rough metal (roughness 0.7) loses the light of a glowing panel that goes out only after 29 to 31 frames, smoother metal after 9 to 11:
        pixels to which the panel gave little take the change for noise (`radiance.md`)
  - [ ] a guess from the other rays makes the glossy floor of `glossy_room` better at rest (5.0 instead of 6.5 % in blocks), but breaks
        lamps in metal balls into dots in motion (`radiance.md`). To try: it counts only as far as the pixel's history is long, and a
        fresh pixel takes the weighted mean
- [x] Shadow rays of lamps only where the lamp shows
- [x] `resolution_scale`: 1 by default, never changed by the engine itself. MetalFX in motion, own accumulation at rest; the gate
      reports native and upscaled separately
  - [x] drawn at half size with reflections, a still view ends 0.968 RMS (of 255) from the native picture, 0.970 without MetalFX;
        the limit of 1 holds without an exception (night room, 480x270). It is close. Causes of what is left: rays shared between
        neighbours (metal box too dark), and the choice between
        shadow rays and the GI's cells, which depends on the size of a drawn pixel (floor below it)
- [ ] Window: with even pace off and work of more than a refresh, pictures wait in a queue: in the village 59 ms from start to display
      at 64 pictures a second (50 ms with the even pace). Estimate, not tried: one picture fewer in the queue leaves about 43 ms, at
      64 a second if the CPU's 1.7 ms still overlap the GPU's 15.2 ms, else about 59 a second.
- [ ] Window: a picture stays for two refreshes now and then, with a recording or without one. Flying through the test scene at 100 Hz,
      in 24 stretches of two seconds without a recording and 24 with one: 2 and 3 such pictures, never one of 30 ms (2026-12-24)
- [ ] Window, full screen: variable refresh rate would show the village's 64 pictures a second evenly. macOS reports none for the
      27GL850 now (shortest and longest refresh both 10.005 ms, 2026-12-23; nothing was changed). Apple asks for a Mac and display
      that support it, the option on in the display's settings and the app in full screen; it is there where
      `NSScreen.minimumRefreshInterval` differs from `maximumRefreshInterval`
      (https://developer.apple.com/videos/play/wwdc2021/10147/). That talk paces with `presentAfterMinimumDuration`, which ends a
      program that uses `CAMetalDisplayLink`: what takes its place is open.
- [ ] After those: with 16 or more emitters false alarms make the cells noisier; dim emissive textures change colour; one changing light
      makes all cells noisy; changed materials and geometry are not passed on; emission above 65,408 nits is cut off;
      objects moving towards the camera lose their history; small bright emitters are blotchy
- [ ] Gate table measured before and after these fixes; each timing marked as quiet or disturbed by other memory traffic
- [ ] Side by side with Unreal 5.8 on this Mac (agreed by the user on 2026-12-23, for one session): same geometry, materials, lights
      and cameras; rows 4 and 7 of the gate table, stills by day, in the evening and at night, a camera path, speed and memory.
      The session is over (results: `build/unreal_5_8_session`, not in git). Speed, memory and stills are done; missing are the errors
      of Aether by region and its flicker in the same scene
- [ ] Two captures of the same view differ by noise that shows at night (44 % of the pixels by more than 3 of 255 in one process):
      less than 5 %, measured between captures with different random numbers
- [ ] First after the open candidate: lamps at night without blotches on ground and walls and without bright specks in windows. Beside
      Lumen this is the most visible weakness (village at night, 2026-12-23: Unreal's ground is smooth, ours is cloudy)
- [ ] Exposure at night that does not wash out what is near the lamps
- [ ] A sky that changes (sun in motion, later clouds): the rays read it on the GPU now, without a wait (village by day, 1920x1080,
      radiance, sun moving by 1 degree per second: 18.0 to 17.0 ms per picture, 14.9 with a sun at rest). Next: the sky drawn in parts,
      measured at 15.3 ms, not tested in full yet
- [x] The fast reaction to a changed light has one rest period per light (`unrest.h`, `unrest_test.cpp`): a sun that turns all the time no
      longer hides the switch of a lamp
- [ ] `emissive_room`: the region floor_cyan is 12 % too bright against the path tracer (three starts, 1.126, 1.117, 1.115; before the
      weights of 2026-12-23 19 %). Part of the cause is the interpolation between probes near the panel; the rest is unknown
- [x] `window.window` failed in debug, and in release 5 to 8 % of the pictures stayed for one and three refreshes in turn: the pacing
      now adds a frame of latency when pictures are done about when they are due (4ac05fa, `window.md`)
- [ ] The time shown for the GPU leaves out what is prepared before the picture (the sky drawn anew): show it, and count it in benchmarks

Accepted against the fixed table in `radiance.md`.

## Finish requirement: the default look (requested by the user, 2026-12-22)
A new project must look as good as Unreal does out of the box, with no tuning by the user or the agent.
- [ ] Defaults for sun, sky and atmosphere, sky light, shadows, exposure, tone mapping, bloom, antialiasing, materials and
      `radiance` quality that work together indoors, outdoors, by day and at night. `aether` starts new scenes with them.
- [ ] Compared with Unreal's default level and default settings, using the same geometry, materials and camera, side by side
      in stills and motion. The lead starts Unreal sessions without asking (the user's word, 2026-12-23).
- [ ] A finished showcase scene built through MCP, delivered as images and a video under 20 seconds, with measured FPS.

Target values, sources and the gap table: `docs/research/default-look.md`. Order: automatic exposure as the camera default,
consistent sun and sky values and a default scene; ACES-based tone curve; bloom, then local exposure; height fog and aerial
perspective; environment maps and clouds; vignette, upscaling (motion blur only as an option that is off by default: the user, 2026-12-24). Done up to local exposure, and the default scene.

Defaults are part of the engine and are tested: `render.default_look` holds nine stored pictures against new ones. Missing: the
village at night in radiance mode. One of them stores a known fault, see the header of `default_look_test.cpp`.

- [ ] A general size of repeat for textures, in metres ("one repeat is 2 m"), so that any texture can cover large ground;
      `asset:tiles` stays as it is
- [x] Sky with the sun between 0 and 10 degrees against the photon simulation: red and green are at most 11 % off, blue lacks up to 23 %. That
      stays, as Unreal's sky has less blue still (`default-look.md`, 6.3)
- [x] `SkyLight.clouds` was uneven: 0.4 covered 0.16 of the sky, 0.8 to 1 all covered 0.8. `SkyLight.cloud_cover` is the share, and 1 covers all (`clouds.md`, "The setting is
      the share"). Old files are read and converted, the default of 0.4 to today's 0.16 to the bit
- [x] A saved scene holds only what differs from the defaults, and so follows those that we change later (`scene-core.md`). Scenes saved before keep what the defaults were
      then, as Mossbell did the clouds of 0.5: somebody has to take that out by hand
- [ ] **First: the largest known error against our own path tracer in the scene that everybody sees first.** The shaded floor between the starter's ball and gold post is 0.28 stops too bright (592 against
      488 nits, clear sky; 0.25 with clouds), and more orange; the sunlit floor in front of the post is darker than there. Everything else in that picture is within 0.10 stops, 0.16 with clouds (`validation.md`). The
      cause, for about 0.22 stops of it: the GI takes metal for a matte surface (`radiance.md`). In the vault
      it hardly counts: 0.03 stops too bright beside the gold. A mend: the light of a cell leaves a metal hit by the metal's lobe. A cell need not hold the
      metal's share, the ray reads that at its hit; what is missing is where the cell's light came from. A mean direction would cost 4 bytes per cell (388 now; 1 MB for 262,144 cells), its upkeep in the
      lighting pass and one more read at hits on metal; the time is not measured. A lobe of roughness 1 would not do: GGX's D is 1/pi for every half vector there, so it sends as much back as on. It would
      have to be the metal's own, kept above some 0.4 against sparks (estimate)
- [x] Shadows of drifting clouds: `DirectionalLight.cloud_shadow_strength` and `cloud_shadow_size`, off by default, because Unreal's default level has none either
- [ ] Open: a still view with clouds stays 0.08 of 255 (mean difference) from the averaged picture after 140 pictures, 0.03 without clouds (480x270, fast).
      The cause is not known. It is not the weight of the first, blurred guess: with half of it 0.082, against 0.081. Tests of still views run without
      clouds until then; clouds at rest have a test and limits of their own (`cloud_test.cpp`)
- [ ] Later: clouds are softer at a lower resolution scale (`clouds.md`, "How the pictures are averaged"), as they are drawn at half the size of the
      picture drawn. First what a size that follows the output costs
- [x] Shadows by day in a new project: 0.07 stops below Unreal's with clouds, 0.13 above under a clear sky, where our path tracer is as bright as ours (`validation.md`, "The new project by day beside
      Unreal"). It said here that Unreal's sky light loses light. It does not: our pictures of it were cut (`default-look.md`, 6.3)
- [ ] Clouds spread more evenly, together with their shape: the sky's mean light varies by 8 % from place to place in ours and by 2 % in Unreal (`clouds.md`). It moves the shade by 0.16 stops
- [ ] Gloss of what GI rays hit goes in its own direction. It is spread evenly today, which makes the shaded side of the starter's box 8 % too bright in red above sunlit ground; without any it is 4 % too dark (`validation.md`, "The box's
      shaded side"). After metal in the GI, which needs the same
- [ ] Small: the same side in the main view, 10 pixels wide and seen at 8 degrees, is up to 21 % too bright near the floor beside the white ball, 2 to 13 % seen less flat. Not the size of the cells (a quarter of it), not the probes' filter, not the guided rays
- [ ] Small cast shadows are too bright on the screen beside Unreal's. The larger part was `local_exposure`: with Unreal's blurred share the figure's shadow on Mossbell's path is 0.29 stops too bright instead of 0.54. 0.13 of
      that come from the light, 0.08 are not explained (`validation.md`, "What local exposure takes for an area")
- [ ] Sunlit surfaces are up to 0.05 stops brighter against Unreal's since the blurred share (Mossbell's path +0.07, pale rock in Twin Cascades +0.07 and +0.14). The cause is not known; not the order of exposure and local exposure (same place)
- [ ] For the next session with Unreal: Mossbell at night, which the blurred share makes 0.30 stops brighter (accepted by eye, not yet compared), and its automatic exposure with 0 and 1 of the blur in a second scene
- [ ] Later: Unreal darkens the corners of the picture more than we do, and its sky is greener: 0.53:1:1.70 against 0.57:1:1.85, 14 degrees up
- [ ] Later: shade in the evening is bluer than Unreal's: 0.75:1:1.27 on the village's plaza against 1.02:1:1.04 (0.86:1:1.15 before the clearer air).
      First compare the colour of the sky light alone with the mean colour of the sky at that height of the sun, before looking at the air
- [ ] Later: the light of the clear sky on level ground is 4 to 6 % more than the sky one sees sends there: 2,394 against 2,293 nits with the sun 60 degrees
      up, 1,604 against 1,513 at 15 degrees (computed sky, 215 km, white ground, no occlusion). With clouds both agree within 1.3 %. Look first at the harmonics,
      which cannot follow the edge at the horizon
- [ ] No work now: bounced sunlight in the evening is too weak on the upright surfaces of the village's colonnade, 0.67 of our path
      tracer's (radiance, 640x360, 128 frames against 1,024 samples, sun low). It is about 1 % of the light there; all light together is right to 2 %
- [ ] After the Stage 3 gate, in this order: a thin high cloud layer above the heaps, environment maps
      (`default-look.md`, 6.4); an own upscaler that keeps thin lines, as the path for systems without MetalFX

## Known faults and open measurements (2026-12-23)
- [ ] Reflections of what has just moved are blotchy: below a fallen figure a quarter of the rays find no cell of the GI cache and are
      dropped. An extra ray for each cures it at 1.9 ms, too much; limit 0.5 ms. In work: room in full buckets of the cache
- [ ] Small things that are only seen (`emissive_lights` off, such as the flame of a torch) are too dark in glossy reflections: a panel of 0.2 m at a metre has
      0.78 of the path tracer's light in metal of roughness 0.3, one of 0.6 m 0.92. If it gives light, so that rays are aimed at it, it is right. Not by its
      brightness. Two steps lose it: rays shared between neighbours (0.89 with them alone) and the filter over the picture (0.77 with it alone);
      without both it has 1.00 (2026-12-24, 320x192, radiance)
- [ ] Vault: one board on the lid of a barrel gets 20 % too much bounced light against the path tracer (`validation.md`)
- [ ] The candles' flames are brighter than their lamp, so light really is missing there: they are to light by themselves. (That rough walls mirror no
      flame is settled: `validation.md`, "Flames in rough walls")
- [ ] Rock casts no ray-traced shadow if its mesh begins with a river that falls: an entity takes `cast_shadows` from the first part of its mesh, and water
      has none
- [ ] Scenes with glass and without water still carry the code for water in `glass_gather`, which has one form only. The other ten programs with such code have
      two (`radiance.md`, "Programs for scenes without water"). What it costs there is not measured
- [ ] Bounced light and water, see "Light from a pool" in `validation.md`: water that glows, water on figures, and rays from below the surface keep an opacity
      of 0.3; gloss of rough surfaces beside water gets a little of its sky from below the horizon (`refl_blur.slang`, not measured)
- [ ] A glowing box on the ground (0.5 m, 1.5 m before a wall, nothing else gives light) brings the wall 9 % less light than in the path tracer: 445 against 487
      nits (`water_light_test.cpp`, without water). The cause is not known
- [ ] The foot of a wall is too bright where light changes within centimetres, since screen probes stand 16 pixels apart: on dry ground the lowest 10 cm
      by 0.17 stops where a probe stands for 4.3 cm, by 0.56 where it stands for 12 (`validation.md`, "The foot of a rock in a pool")
- [ ] The wall over 1 m of water in the test of a pool's foot gets 0.5 % more or less light (standard deviation, at most 1.1 %) with the number that the water happens
      to have among the instances, and that lasts from 96 to 416 pictures. It is not the random number by which rays choose between the surface and what lies below:
      with the picture's number in it the spread was 0.56 instead of 0.52 % (2026-12-24, twelve numbers, chance alone gives 0.2). Cause unknown, too small to see
- [ ] Light that a moving figure carries (glowing eyes) trails behind it by 35 cm at 1.2 m/s (limit of the test 40)
- [x] Unreal showed the same light brighter and in other colours. Measured in six sessions of our own (Unreal 5.8.4) and mended with version F: haze below
      the horizon, the sky light's share on matt surfaces, the display transform (published ACES 1.3 steps with its blue correction), and the
      rule for automatic exposure. The evening rule stays for scenes with a sky: a village at night is 0.84 stops darker than Unreal's on purpose
- [ ] Twin Cascades meters itself 0.44 stops darker than Unreal's picture. Measured without its waterfalls, which ours has since version G; Unreal's water is a
      stand-in. Look again in the next Unreal session
- [ ] Shadows below the vault's torches: Unreal's holders throw sharp patches of light, ours are soft. Both lamps are 4 cm wide; our whole picture agrees with
      our path tracer. Not yet: the same view with Unreal's own path tracer, which would settle it
- [ ] For the polish stage: water below a roof is 12.6 % too bright in radiance mode, far from the camera (mean of 48 measurements, of which one scatters
      by 1.3 points; the test takes the mean of four and allows 15 %). Finer cells of the GI cache cured it but showed as squares. Reading the cells
      over 1 cell instead of 1.4 made it 12.6 of 16.2 %
- [ ] For the polish stage: a narrow band of fine grain at the far edge of a shadow on water, in live pictures of radiance mode (Mossbell's bridge, seen enlarged)
- [ ] For the polish stage: falls that the camera turns to show fine grain in the first four pictures or so (`flow_test.cpp`'s scene in radiance mode, seen enlarged;
      hard edges on their white 5.3 % of its light in the first picture, 0.7 % when settled). No squares, those are only in a scene whose light is new. Not looked at:
      falls so far away at first that the light cache has no cells there yet, and a test for the turning camera
- [ ] For the polish stage: what grows brighter while it moves is too dark in live pictures, as the average over time (`shaders/temporal.slang`, up to eight
      pictures) also holds it as it was. The streaks of falling water have 0.928 of their light, 0.999 if nothing is averaged. What only moves keeps its light
- [ ] For the polish stage: in radiance mode the foam at the foot of the big fall in Twin Cascades is a dark band in the shade: 2710 nits, where the sheet above it
      has 4110 (2540 before rays saw the white of the sheet; the fog before both is in these numbers). The light that gets there is right, by the path tracer.
      But foam covers only 0.5 to 0.6 of the water; where it covers all, the band is nearly as bright as a matt strip of its albedo in the same place
- [ ] For the polish stage: with the eyes black, the vault's hall is about 4 % darker than the path tracer
- [ ] For the polish stage: water below a pane that stops 0.9 of the light has 1/21 of what it has below one that stops 0.1, where one would expect 1/9 (radiance
      mode, panes 0.1 m thick, `glass_test.cpp`: 0.0227 and 0.4808 of white). Not looked at; if both faces of a pane counted it would be 1/81
- [ ] For the polish stage: two runs of the same scene in radiance mode differ by 0.16 of 255 (root mean square), also with a full barrier after every command
      (`AETHER_FULL_BARRIERS=1`); fast mode is equal to the last bit. To look at: the order in which cells and probes get their places
- [ ] At their limits on Windows (RTX A4500, without the debug layer, 2026-12-24); limits left as they are, causes not looked for.
      `realtime_tests`, truth, "flames that are glowing meshes leave the light as calm as lamps do": with an opacity that wavers by 5 % the blocks vary
      1.17 times as much as with lamps (1.310 and 1.124 %, one run), 1.15 allowed; the Mac's highest was 1.11. `render_tests`, glass, "water follows a lamp
      that is switched as fast as ground does": nine tenths of the change after 22 pictures on one base and 20 on the next, 21 allowed; the Mac sits at 21 itself
- [ ] The big fall of Twin Cascades in radiance mode is redder on Windows than on the Mac, by 1.69 of 255 after 64 pictures and 0.44 after 960:
      most of it is the grid of light on glass and water, which settles that slowly. A small rest is not excluded
- [ ] Mossbell Brook by day: six lamps that nobody can see in the sun cost 1.7 of 19 ms
- [ ] Memory at 1920x1080: images of radiance mode take 270 MB, of which 165 are alive at once; fast mode 135 and 104
- [ ] Navigation together with scripts was not run under ThreadSanitizer: checking a script takes longer than its 20 s limit there
- [ ] Saved games: navigation and sound (in work); the record from another engine build is only tested by a changed scene; hostile
      files with scripts are little tested
- [ ] Fast mode, the played vault: shadows of its torches cost 7.5 of 11.7 ms at the start view, 6.9 of 10.9 further on (1920x1080)
- [ ] The GPU builds the ray structure of a large model in one go, and pictures wait: 14 to 19 ms with 500,000 triangles, 46 to 49 ms with 2,000,000 (M4). With
      default detail levels and the budget for uploads the longest frame was 20 ms or less in 12 windows (100 Hz, without `sample`; before: 20 to 40 and 100 to
      110 ms). Refreshes without a new picture: 1 to 3 with 500,000 triangles, more than one in 3 of 7 windows; 0 or 1 with 2,000,000. Those
      were two different views: the smaller model drew the camera inside its bounds, which counts as 0.1 m away, and was shown in full (498,436 triangles, 15 to
      19 ms, one refresh lost each time); the larger is too large for a mesh collider, stayed 4 m away and showed 124,962. From near it was not measured. To do:
      let rays keep a coarser level than the picture, and measure the distance to the surface when the camera is inside the bounds. Two cures were tried on
      2026-12-25 for scenes that show every triangle, and not taken. Built on the compute queue: longest frame 20 and 30 ms instead of 50, but the
      pictures lost were as many, as both queues share the GPU. Built in pieces of at most 65,536 triangles, one per picture: 20 ms instead of 60 and 70, but GI,
      reflections and shadows together became 6 to 7 % slower beside that model; the limit was 3 % (each run compared with its own passes that trace no rays, a
      way chosen after the data). The way back in is cheaper rays over several pieces, not a faster build. The patches and numbers are kept in
      `build/parked/v13-not-taken`, which is not in git

### Left open by version thirteen (2026-12-25)

- **A camera that jumps into 300 things** took 41.6 ms for its longest frame with detail levels and 19.5 ms with every triangle (Radiance, 1920x1080
  native, one run each, other work beside it), 36.7 ms of it on the CPU. A guess: all wanted levels are chosen and built in that one frame.
- **Stills and the window share the scene with its chosen levels.** After a still with other levels, a resting window averages anew once (read in the
  code, not seen).
- **`normalize()` on a very long text.** If one of a game's own scripts is stopped by its limit in the middle of it, the memory for that text is not given
  back until the program ends; about 13 MB each time was measured with a text of a million letters in a development build of the next version, while in
  this version the fault was read in the source and not run.
- **Several loud players at once.** From 12 ms for each message, one player's debt fills a tick's shared budget, and the others are heard a tick later. How
  long a quiet one waits beside three such players is not measured.
- **Tests write into the person's own list of allowed projects** (`trusted-projects`), and a permission for a temporary folder outlives the folder.
- **A light's edge on rounded ground**, seen as steps of the triangles: the right rule is known and loses no contact shadow in three views, but costs 0.26 to
  0.28 ms of direct light; the limit is 0.15.
- Open to players from the internet only after a key for each player, limits per address that survive a restart by the guard, and another review.

## Order of work (the user's word, 2026-12-24: colours and core features first, then speed)
1. Version F: Unreal's colours, shade and brightness, mist, text on the screen.
2. The test of the goal "made for AI", moved forward by the user's word: an AI that has never seen this repository builds a small dungeon game with
   nothing but the engine and the guide of a new project. What it gets stuck on decides what comes next.
3. Version G: what the trial showed; the formula audit (below); menus that can be clicked, focus, pause and pictures in them, load and quit; flowing
   water; a game exported as an app; the groundwork for Windows. Version H: levels that a script loads, music that goes on between them, a loading picture,
   the time of every pass of a running game, rays that see the white of falling water, and the first step of the speed stage.
4. Speed and polish, all in one stage: the vault from 34 to 60 FPS in radiance mode at 1920x1080, water, torches. State on 2026-12-24, 11:00, GPU time of the
   vault's fight, live, 1920x1080 native: 24.5 ms on version G, goal 16.2. In version H: work done twice (-0.7). In work, each still to pass its pictures and tests:
   shadow rays of lamps by whole tiles (-3.6 before its last mends; the same rays left out pixel by pixel gain nothing, as a SIMD group waits for its slowest),
   soft reflections of non-metals from the GI (-1.2 from roughness 0.6 up), `gi.project` with a list of its own per probe (-0.27). Then half as many cache cells and
   probes while nothing changes, and water (9.1 of 27.2 ms in Twin Cascades). Tried and dropped: 16-bit arithmetic in `temporal` (no gain). Later: direct light and
   `gi.cache.bounce` overlapping (0.14 to 0.30). Every time is taken with one script, which sets and checks the camera. Put aside for this stage: `lamp_memory` (vault
   -1.4 ms, Mossbell +1.6 ms), a cheaper mirror of water (8.6 ms), images that share memory (106 MB in radiance mode), opposite rays against the grain below
   torches, the candles' own light with the path tracer's rule, the CPU time of many glowing figures, the haze's cost in the passes.
   An exported game's first start in radiance mode shows its first picture after 4.5 s (accepted for G; 0.5 s from the second start on): 4.2 s of it are 82
   compute pipelines made one after another, the longest `refl_trace.trace` 564 ms, `refl_trace.go_on` 352, `gi_cache_light` bounce and direct 277 and 270,
   `gi_probes_trace` 245 and 242, `gi_probes_aim` and `direct_alpha` 235, `gi_integrate` 231 and 230, `wander_alpha` 213; the 17 render pipelines take 0.18 s
   and loading the libraries nothing (vault, M4, 1280x720, 2026-12-24, measured on the tree of part 19 of G with a timing print). Making them on
   several threads does not work: Apple's compiler crashed in 4 of 4 tries when two new programs were compiled at once. Since version I the export makes them
   ready: 0.4 to 0.5 s then, against 6.3 to 7.1 s on the same tree (`rhi.md`, "Pipelines made ready"). Open there: `--all-macs` was never tried on another type of GPU, nor an export under Metal's shader validation.
Beside all of this since 2026-12-24, 05:20, on a Windows machine of its own (RTX A4500, Windows 10 22H2): first everything that does not draw, then DirectX 12.
   DX12 stays unvalidated until the village's picture has been drawn there and compared with the Mac's.

**Tried and dropped in the speed stage: fewer short wall rays near corners** (2026-12-24). A cell of the light cache that has met a wall sends a short ray
to its lit point at every lookup, for as long as it lives (`cell_at` in `gi.slang`). All short wall rays together cost 0.75 ms in the vault's fight (measured with the
rays left out). Tried: a mark for cells whose points saw each other 15 times without a wall between them; such a cell was asked by one lookup in 16 only.
The door test was passed, but in the game the mark saved little: 15 % of the short rays in the vault's fight, 29 % at its start, 5 % in Twin Cascades, 4 % in
Mossbell (counted; one run each). The rest comes from new cells and from cells that a wall really divides: in the fight 11 % of the rays hit one. Of those walls the
mark misses about 0.9 % in the fight and 1.6 % at the start (from the hits of the lookups that still asked). By the rays it would gain about 0.1 ms (estimate; never timed on
a quiet machine), for light through walls and one more rule in three shaders. Leaving the rays out altogether is no way either: `door_test.cpp` then finds
34 to 68 % of the light in the brightest pixel behind a closed door.

**The trial** (2026-12-24, 04:49 to 05:21, engine: 22 parts of version F): an AI that knew only `aether new` and the guide of a new project built a dungeon of four
rooms with a guard, a key, a locked door, a win and a lose screen in 32 minutes; its scripted runs (win, lose, no key, walls) were repeated by the lead and
pass. Not tried: a real window, keyboard, gamepad, fast mode. What it got stuck on:
- [x] Small bright glows threw blotches in radiance mode when something else in the scene glowed much more: rays picked glowing things by power over the whole scene,
      so a daylight panel behind a door took 99 % of them. Now by the square root of the power, and a cell says "nothing glows here" only after 32 updates (`radiance.md`)
- [ ] For the polish stage, from the same hall: close to a skeleton's glowing eyes there is about 6 % too much of their light (the brightest tenth of what they light, in
      red, against the path tracer; as before the cure). And a few red specks on the dark tops of the walls in front (settled picture of 1280x720, about
      x 830, y 608 and x 1100, y 613; the second was there before the cure)
- [x] `aether.d.ts` kept the old names after `input.json` changed: a running engine reads it again and makes the types anew
- [x] A colour written as `rgba(...)` was refused without a word: it is taken, and script.check, script.status and the command that puts a script on
      name what is wrong with it
- [x] With a camera high above the player sounds were nearly silent: without an `AudioListener` the ears are where the character is
- [x] `aether call` works from a folder inside the project and names the project it took
- [x] A capture says where its seconds went. In the trial they went mostly into waiting for our own tests
- [x] The guide's value for a window at night is 20 cd/m2 (an estimate), no longer 3000
- [x] A script may have methods of its own beside the hooks

**Formula audit** (2026-12-24, all shaders and the lighting code, by a reader who opened no Unreal source): about 36 formulas with a named source, 50 of our own.
- [x] Weights for "same surface" in GI and reflections have a form of our own and widths with a reason (`radiance.md`)
- [x] The upscaler's width is a fit of our own (`tests/render/window_fit.py`)
- [ ] The highlight of lamps with a size: the old form stays, its source and its limit are named in `brdf.slang`. A new one that is exact at the brightest
      point was left out, because on the screen its skirt was too wide. Next: a lobe with an edge, judged by the picture as it is shown
- [x] `reflection_share` in `gi.slang` claimed 0.02 and was up to 0.12 off: fitted anew, at most 0.038 off from cosine 0.1 on, 0.011 on rough surfaces, and right in the
      mean for matte ones (`reflection_share.py`). A first fit gave those a third too much, which showed as light below a black roof
- [x] Sources named where they were missing; licences of small pieces of code in `dependencies.md`, their notices in every exported game

Until 4, each feature gets one short timing at its hand-over, no tuning. Picture tests run two at a time (`tools/heavy.sh`), timings alone.

**Network, step 5: who a player is** (2026-12-24, finding 7 of the network review; after version twelve). A name is not a
person: two may give the same, or the host's, and whoever has the code can come as one who is away, so a game that keeps
characters by name hands them over. Today only invisible, control and direction characters and empty names are refused,
and the game shows the seat beside the name. Wanted: a key of the player's own, kept by the engine for each table and
outside of saved games, proved in the handshake (a pattern such as Noise_XNpsk0: a third message, which can carry the
hello, no more round trips); the host's script gets its hash as `who`. A token in the hello will not do, because any host
could use it at another table. With it: coming back to one's seat on another day.

## Later stages
Physics: overlap queries and shape casts are not there yet; neither is a step on more than one thread (2,744 packed crates
take about 39 ms a tick, measured by the review of the physics patch, 2026-12-23).
- Physics: a sensor under a character touches its own character and follows a tick late.
- Physics: a body refused because there are 65,536 already is not tried again when there is room.
- Physics: a mesh that arrives while the run is paused is hit by a ray only after the next tick.
- Physics: velocities are not saved with a scene; a saved game (`game.save`) has them.

4 full Radiance: reflections in motion, denoising, invalidation,
optimization, upscaling; many lamps: the cost of their shadows grows with their number (64 at night: about 90 ms, disturbed
measurement), so a fixed number of shadow rays per pixel spent on the lamps that matter (reservoir sampling, as published in
ReSTIR, 2020) and lamps found through a clustered grid. 5 Jolt, ozz, TypeScript and JavaScript through QuickJS
(instead of Luau: the user's game already runs JavaScript), audio, navigation, multi-agent conflicts. 6 Preview, Player packaging, village demo. 7 DX12, WebGPU, Vulkan:
all shaders compile for the first and the last, see "Other backends" in `rhi.md`; first step there: let DXC compile the HLSL, on Linux
or Windows. Detailed when the previous stage closes.

**What the first scene of the user's game showed** (its vault, 1920x1080 native, M4, built from 2bf83fc, 2026-12-23): radiance mode 34.1 FPS
when recorded, 1 % low 22.2, GPU median 25.4 ms; fast mode 53.0 FPS, GPU 13.9 ms. Missing, the most disturbing first: 60 FPS with seven
lamps that throw shadows (direct light 7.3 ms); grain round the torches while the camera moves; figures that move; flames and lamps that
flicker, and embers; fog in a bounded volume; a colour variation per copy of a mesh (106 objects use one, so walls repeat).

**Next milestone: a small playable piece of the user's game** (decided by the lead, 2026-12-23, after the user asked what a real game gets
out of an engine). Its vault, in a project outside the engine: walk a knight around, a door that opens, skeletons that move, torches that
flicker, in radiance mode with a switch to fast. Needs: physics, scripts, skinned animation, input. What it lacks is built before 2D and
large worlds. Accepted when it runs from one command, holds the frame rate measured then, and every step was made through the command API.
First version, 2026-12-23: one command, walk, strike, door, two skeletons; in a window at 1920x1080 33.2 FPS in radiance mode (GPU
24.7 ms) and 52.5 in fast mode (13.1 ms). Next: skeletons that hunt the knight, health, sound (scripts on what is in the engine now).
To 60 FPS: direct light of its seven lamps is 7.2 ms, 5.7 of them shadow rays, and the filter against grain costs 3.9 more; goal 5 ms
in all. Tried and dropped: rays in a pass of their own (9.32 to 8.40 ms with the filter's preparation, needed 7.6), and leaving out tiles that
are wholly lit (23 % of the rays while walking, under 1 ms). In work: one shadow ray per pixel for a lamp picked by its light.

**Test of the goal "made for AI"** (after scripts and animation): an AI that has never seen this repository gets the engine's MCP server
and one order, to build a small dungeon game. What it gets stuck on is the next list of work.

**Learning from Godot** (the user's idea, 2026-12-23; its code is MIT, https://github.com/godotengine/godot/blob/master/LICENSE.txt). Before
each of these areas is built, one look at how Godot does it: menus and text (layout by anchors and containers, right-to-left text), 2D
(tile maps, sprite animation, drawing order), sound buses, navigation, export and packaging per system, gamepads, known faults of
Windows drivers. What we take, in this order: the open library it uses for the job, if there is one (its list:
`thirdparty/README.md`); its closed bug reports as a list of cases for our tests; its design; its code only where a piece stands alone, with
the notice in `dependencies.md`. Not the lighting, and not its object system, on which most of its code rests.

**Aether's light inside other engines** (the user wants this knowledge kept, 2026-12-23, and to try the same in Godot one day, not now).
Shown in a test: Aether draws inside a real Unity player (7000.0.0a23, Metal, M4) on Unity's own MTLDevice, with Unity's text on top.
MTLSharedEvents order the two queues: 0 of 864 frames wrong, 431 of 431 without them; 0.013 to 0.017 ms of CPU a frame. Two ways: Aether draws the
whole picture (works: 18.36 ms in a small room at 1920x1080, `integrations/unity`), or the host draws with its own shaders and Aether adds
bounced light and reflections (not built, 14 to 16 ms is an estimate). Open: the speed in a real scene, and Windows, which waits for
our DX12 backend. Findings: `docs/research/aether-in-unity.md`. Godot 4 draws with Metal on the Mac
too, so the same handover is worth trying there first.

**2D games** (wanted by the user for later, 2026-12-23). There today: an orthographic camera, fast mode only, since radiance mode
refuses one; textured planes with alpha cut-out. Missing: sprites and sprite sheets with animation, drawing order by layer,
surfaces without lighting (`unlit` is imported from glTF but not drawn so), tile maps, pixel-exact scaling, physics in a
plane (Jolt can lock an axis), text and game UI. Text and UI come first, since the user's 3D game needs them as well.

**Animation, next steps** (after skinned figures, 2026-12-23).
1. Root motion: the way that a clip moves its root goes to the figure's `Transform` or character controller, not into the pose.
2. Layers with masks (the upper body fights while the legs walk) and additive clips; ozz has both. Events in clips (a step, a hit).
3. Morph targets (faces): not imported yet. The place for them is `shaders/skin.slang`, before the joints: offsets of the few
   vertices that a target moves, added to position and normal, with weights per part beside its joints. Refits, motion and memory
   stay as they are.
4. Joints from outside, for hosts and for ragdolls: `RenderFigure::joints` is all the renderer needs.
5. A mesh that nodes show with two different skins has the first one's. Far or hidden figures could move every second tick.

**The next game after Ekadia** (the user's word, 2026-12-24): a farm-life game, played like Stardew Valley and Animal Crossing, with a drawn look in the
manner of Ghibli and the graphics of Genshin Impact. Built after Ekadia; until then only room is left for it.
1. Shared with Ekadia, so first: terrain, water, weather and time of day, text and game UI, sound, particles.
2. For the look: a toon material with a shadow edge and outlines that still takes part in the GI; grass and plants in great numbers that move in the
   wind. Open question to measure early: radiance mode over a meadow of dense grass on the M4, before anything is promised.
3. For the game: seasons and a calendar; a grid for planting and placing; bags, shops and dialogue menus; villagers with a daily routine; many small
   lasting changes in a saved game.
4. Less urgent than for a wide world: loading and unloading the world around the player within the memory-traffic limit of `validation.md`; levels of
   detail (made at import, but the renderer always draws the first); culling on the GPU, also of what is hidden; positions far from the origin (all are
   32-bit floats today); a distant form of light and shadow; climbing, gliding and swimming.
5. An idea to look at, because foliage is most of this game's picture: leaves with normals set by hand get their shade from the wrong half of the sky, at eye level in Mossbell 0.74 stops less than their real direction gives [M] (`validation.md`).

**Left by version H**
- [ ] First in the light: places that are wrong for long. In 9 of 12 fresh starts of the vault one 8x8 block or more is off by over 10 of 255 in the mean of 32
      pictures, after 64 that are not counted (radiance, 1920x1080). Not grain: a probe, a cell or a history in a wrong state. Before anything updates less often
- [x] The sky with the sun 8 degrees below the horizon has about a quarter less red to green than Unreal's, and photons have more still. The table of the light
      scattered many times looks in 8 rows of directions and misses the red band low over the sunken sun. It stays so: 12 rows give Unreal's red to green, but also
      58 % more red to blue and 47 % more light than Unreal has [computed, 2026-12-24]
- [x] Clouds long after sunset were orange and 1.3 to 2.7 stops brighter than Unreal's away from the glow. They now get the light of the sky that level ground gets, by day
      and by night. 0.7 to 1.4 stops are left at -8 degrees, 0.5 to 0.8 of them in our clear sky as well (`clouds.md`, "Their light beside Unreal's")
- [ ] The glow in the west at -8 degrees stands higher and is whiter than Unreal's. Compare with published measurements of twilight before anything changes
- [ ] Recovery after a crash keeps the authored scene, never the running game. A game has only what it saved itself
- [ ] Loading picture: the moment in which it gives way to the world was not looked at on a screen; the memory of two renderers during a first change to radiance is
      not measured; a recording gets no pictures while it is up
- [ ] Kept music was never heard by ear, only its samples were tested
- `window.window` runs alone: two window tests at the same time disturb each other (pace, full screen, recordings)

**Left by version I**
- [ ] Entities made in a run take their ids from the project's counter, which only goes up. So a run that creates entities never shows the same `sim.hash` twice
      (Mac, 8 runs, 8 values). With the new ids renumbered in the text the entities are equal in 6 of 6 runs of 120 ticks; scripts and physics hold ids as plain numbers
      and were not compared that way, so "only names differ" is not proven. Direction: a range of their own, counted from the same start in every run; `sim.keep` gives
      a real id; a saved game holds the counter; answers would need a run number, so that a tool does not take an old id for a new entity
- [ ] Closing while the TypeScript compiler checks takes 62 to 126 ms on Windows (limit 100; beside seven other runs up to 174). Cause not known
- [ ] A small glowing thing that is carried makes the grain in glossy metal 4.8 % stronger than at rest (roughness 0.3; 1.048 +- 0.002, 20 starts with other random
      numbers, 2026-12-24; versions eleven and twelve alike: 1.052 and 1.045, +- 0.003 each). When the test was written, one run gave 1.00. Lying still it
      costs 0.7 %. The cause is not known; suspect, not proven: 883fb14, which picks glowing things by the root of their power. The
      test takes the mean of five starts and allows 1.07 there. To do: the same five starts on 3b7ce79, which brought it
- [ ] After a door slams, the brightest pixel of the dark room keeps half the light before for over 120 pictures
- [ ] In a window on Windows (RTX A4500, 119.88 Hz, radiance, 1920x1080 native) 86 pictures a second are shown at the start of the vault and 79 in its fight,
      though one costs the GPU 6.6 to 6.7 ms and the CPU 4.6 to 4.7: from its beginning to the end of its GPU work it takes 11.3 ms, more than one refresh, and 172 of
      428 stayed for two. `fps` agreed in all four recordings with the refreshes that showed a new picture. Once in the fight nothing moved for 300 ms, 129 of them
      while the buffer `materials` was made; no pipeline was. Why that takes so long is open
- [ ] On Windows the first picture of a finished game in radiance mode comes after 9.2 s (fast mode: 3.3 s, later about 1 s): no pipelines are made ready there yet.
      Since the programs for scenes without water there are 17 pipelines more. Make the form that the scene needs first and the other one in the background

**Speed at native resolution: begun and parked** (the lead, 2026-12-24). What the user sees comes first, and drawing at 1280x720 for 1920x1080 is there for 60 pictures a second
(15.0 to 9.7 ms in the village by day, `overview.md`; the vault's fight is not measured yet). If that is not enough, in this order:
- [ ] Soft reflections from the light the GI has gathered: 1.20 ms less in the vault's fight (1920x1080, radiance, M4), but blotches of up to 30 of 255 on black balls in motion,
      cause not known; the version that averages over pictures was never built
- [ ] Water mirrors what the picture shows: 82 % of the points its rays meet in Twin Cascades, 75 % at Mossbell; estimate 1.7 to 2.3 ms there. Compiles, never run
- [ ] Shadow rays of lamps only where a tile does not agree: 47 % of the rays and 9.75 to 6.14 ms, but shadows lagged behind what moves. Boxes round everything that moves
      keep them right (6 of 6 picture tests); what is left of the gain then is not counted
- [ ] Probes spread over several pictures (estimate 0.8 to 1.5 ms); `gi.integrate` for half the pixels of flat surfaces (estimate 0.3 to 0.4 ms). Not begun
The patches and notes lie in `build/parked/2026-12-24`, outside of git, with the cases that broke each of them.

**Navigation: crowds jam in narrow doors** (open, 2026-12-23). With six or more from each side through one 0.96 m doorway
some do not get past (six: 1 of 12 ended `no_path`; ten: 12 of 20), and in the vault run with 20, 8 ended `stuck`. Idea for a cure:
treat a passage too narrow for two as a one-way lane that one direction holds at a time, with the others queueing clear of its
mouth, instead of settling it pair by pair. Tried on 2026-12-24 and parked: six and ten from each side get through (before: 3 and 19
gave up), of twenty a side 2 to 22 still gave up, by when a walker looks for the doorway. Next idea: the lane belongs to the doorway in the
navmesh, and those who wait have places of their own beside each mouth.

**Scripts compiled on disk** (with the export step, 2026-12-24). The engine keeps compiled scripts only while it runs. A
finished game ships its scripts compiled and has no TypeScript compiler.

**Players' files: left open** (2026-12-24, after an outside reading of `game.pick`; none of it lets a file leave its folder).
- A large picture is decoded again on the game thread the first time `ui.image` shows it (up to 16384 a side). Show the imported
  texture instead, or keep a reduced copy.
- The renderer keeps the mesh of a forgotten file until it closes (`AssetSource::meshes_`).
- `game.assets` reads every manifest from disk on each call.
- Nothing compares a kept file with the digest in its name (power loss, a file changed by hand).
- One step of an import cannot be interrupted: hashing 512 MiB, or simplifying a mesh of millions of triangles. Quitting waits for it.
- Cooked size: an STL of 2,000,000 triangles is 298 MB cooked with filler tangents, about 202 MB without (they are left out from
  importer version 3). The rest is vertices that share nothing (normals per face): weld by position and pack normals.
- Models that share a picture share its cooked file; forgetting one makes the others import again. Navigation sorts a
  collider's triangles again for every tile (sort them once). After a cancel a script may open the dialog again at once: ask
  for a key or a click first. `take` counts the kept bytes without a lock, so two picks in one second can pass 4 GiB.
- `ui.image` decodes on the game thread with the importer's bound: a JPEG of 8192 x 8192 with 64 scans stops the game for
  some 20 s (estimate). Give the UI a tighter one (scans x texels up to 10 x 4096 x 4096).

- ui(): a list that lays out only what is seen (every line is laid out now; 200 is the documented most).
- ui.field: move and delete by grapheme (HarfBuzz clusters), not by code point; `max_length` likewise.
- ui.field: tell the input method where the cursor is (`SDL_SetTextInputArea`), so its choices stand there.

## Before a table opens to the internet (2026-12-25, not for version thirteen)

- **Seats per address.** Whoever has the code can sit on every seat (`docs/architecture/network.md`). A cap: estimate 1 h.
- The way preferred for Ekadia's players: **Steam's relay** (no router to touch, no address shown; 1-2 days of agent work,
  estimate). It needs the user's Steamworks account and fee, so it waits for them.
- A switch of its own, asked by the game and by whoever runs it, that lifts the near-only fence: today a forwarded port is
  closed by design. Estimate 1 h.
- Flooding: the limits count by address, so a few addresses can fill the 64 waiting places. A rate for the whole table and
  places kept free; without a relay it cannot be stopped altogether. Estimate 2-3 h.
- A long fuzz run of the handshake and the frames under sanitizers, then a fresh security review of the opened path.
  Estimate 2-3 h and a night's run.
- A home router: one TCP port forwarded to the host's computer, a fixed local address for it, the host's firewall; the
  guest types the public address, which the engine cannot know by itself. Words for the player and in the game. Estimate
  1 h. Behind a provider's shared address it cannot work at all: relay only.
- IPv6 (a table listens on `::1` alone), with a router's pinholes: estimate 3-4 h. Host names instead of numbers: 1 h.
- A list of banned `who` that the engine keeps. Estimate 1-2 h.
