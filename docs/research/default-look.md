# The default look: what a new project must match

Date: 2026-12-22. Status: research input, not a design decision. Goal: docs/backlog.md, "Finish requirement: the default look".
No Unreal source. Nothing was built or rendered for sections 1 to 6; the values marked [R] were read later, from a new project.

**Labels.** **[S]** sourced from Epic's public documentation. **[S3]** sourced from a third party, so weaker.
**[M]** read in, or computed from, Aether's code. **[E]** estimate. **NF** not found (do not fill from memory).
**[R]** read on 2026-12-23 from the installed editor 5.8.4 by its Python interface: a new project's Basic level, and a new
`PostProcessSettings`, which holds the defaults of the type; a project's own settings may differ from those.
Short keys such as [CV] are listed in section 7.

## 0. What matters most

1. **A new Aether scene is empty and black**, and a scene camera uses fixed EV100 12, not auto exposure [M].
2. **Unreal's default exposure is brighter**: compensation is +1 stop [CV]; Aether's meter puts a grey card at 0.18 before the curve [M].
3. **The tone curves differ.** Unreal: ACES-based with five stated parameters [TM]. Aether: its own power curve [M].
4. **Aether has no bloom and no local exposure** [M]. Unreal turns both on [CV].
5. **Indirect light and reflections.** Unreal: Lumen for both [CV]. Aether's default mode `fast` has no bounce light, and neither mode reflects the scene [M].

## 1. Level templates

| Item | Value | Source |
|---|---|---|
| "Basic" level | floor, sky, player spawn, ambient lighting | [S] [BASICS] |
| "Basic" level actors | Directional Light, Sky Atmosphere, Sky Light, Exponential Height Fog, Volumetric Clouds | [S3] [ALGO] |
| Same, plus | Player Start, Post Process Volume ("standard template") | [S3] [WOLD] |
| "Open World" level | editable terrain, directional sun light, sky and atmosphere, volumetric clouds; World Partition on | [S] [OWL], [WP] |
| Directional light intensity | 6 lux in the Basic level, above the air (a third party said 10 [S3] [80LV]) | [R] |
| Sun angular diameter | 0.7357 degrees in the Basic level; 0.5357 is the default of the type [S] [PY-DL] | [R] |
| Sun colour without temperature | white, D65 | [S] [PY-DL] |
| Sun elevation | 49.5 degrees | [R] |
| Colour temperature | 6500 K, on; the colour itself is white | [R] |
| Sky light | intensity 1 (a factor), real-time capture on | [R] |
| Height fog | density 0.0436, falloff 0.2, own colour black (it takes the light of the sky), opacity up to 1, from distance 0 | [R] |
| Cloud layer | from 5 km up, 10 km high | [R] |
| Sky atmosphere | per km at the ground: Rayleigh 0.00580, 0.01356, 0.0331; haze scatters 0.003996 and absorbs 0.000444, anisotropy 0.8; ozone absorbs 0.00065, 0.00188, 0.00009. Ground albedo sRGB 170, which is 0.40. Rayleigh scale height 8 km [S] [SKYATM] | [R] |
| Floor | tiles of 1 m, by turns 0.18 with roughness 0.5 and 0.23 with 0.65 (which has which was not read), thin lines of 0.34; 0.21 on average over tiles and lines | [R], 2026-12-24 |
| New point or spot light | source radius 0, intensity 5000 without a unit, range 10 m, shadows on | [R], 2026-12-24 |

**Ours since 2026-12-24.** The floor of a new scene has our own tiles, 0.21 on average, and roughness 0.565: the single value that reflects sun and sky most like halves of 0.5 and 0.65 do.
A new point or spot light has a `source_radius` of 1 cm, 5 before. In the vault 1 cm gave the holders of torches the clearest shadows and the calmest picture
(validation.md). Lamps in imported glTF files get it too. What it does to highlights [M, balls 0.5 m wide, a lamp of 1000 lm about 2 m away, 1280 x 720, radiance]: the brightest spot is
1.4 to 1.7 times as bright at roughness 0.05 and 0.1, 1.06 to 1.1 times at 0.2, unchanged from 0.4 on. While the camera moves in steps of 0.31 pixels that spot varies by 10 % instead of 5 (at 0.05), the light
of the whole ball by less than 2 % as before. 0 cm is within 3 % of 1 cm in all of this. The floor for measurements (`plain`) stays 0.18 with roughness 0.8.

## 2. Post-processing

| Setting | Unreal default | Source |
|---|---|---|
| Auto exposure | on, histogram method (64 bins) | [S] [CV], [AE] |
| Meaning of the metered value | average scene luminance is treated as middle grey (18 %) | [S] [AE] |
| Exposure compensation | +1 stop (project setting `AutoExposure.Bias`) | [S] [CV] |
| Range units | EV100 ("extended luminance range" on) | [S] [CV] |
| Min / max EV100 values | -10 and 20 | [R] |
| Adaptation speed up / down (f-stops per second) | 3 and 1 | [R] |
| Adaptation shape | linear, then exponential within 1.5 stops of the target | [S] [CV], [AE] |
| Histogram low / high percent | 10 and 90 [R]. Suggested ranges 70-80 and 80-95 [S] [AE] | |
| Metering mask | none stated | |
| Black pixels in the histogram | weight 0 | [S] [CV] |
| Local exposure | highlight and shadow contrast 0.8 each as project settings [S] [CV]; 1, which is none, in the type [R] and in our comparison project, see 6.3 | |
| Tone mapper | filmic, "matches the industry standard set by ACES" | [S] [TM] |
| Slope / toe / shoulder / black clip / white clip | 0.88 / 0.55 / 0.26 / 0 / 0.04 | [S] [TM] |
| Blue correction, expand gamut values | 0.6 and 1, so saturated colours leave Rec. 709 | [R] |
| Bloom | on; quality 5; "standard" (sum of Gaussians) is the game method | [S] [CV], [BLOOM] |
| Bloom intensity | 0.675 | [R], [S3] [OWL-L] |
| Bloom threshold | -1, so every pixel blooms (meaning of -1 [S] [BLOOM]) | [R] |
| Vignette intensity | 0.4 | [R] |
| Lens flare | off | [S] [CV] |
| Chromatic aberration intensity | 0 | [R] |
| Film grain | 0 | [R] |
| Motion blur | on [S] [CV]; amount 0.5 [R]; maximum length NF | |
| Ambient occlusion (screen space) | on | [S] [CV] |
| Colour grading and white balance values | neutral [S3] [ALGO]; method "White Balance" [S] [TM]; numbers NF | |
| Output | SDR, sRGB / Rec. 709 transfer, HDR output off, 10-bit back buffer | [S] [CV] |

## 3. Antialiasing, lighting methods, quality level

| Setting | Unreal default | Source |
|---|---|---|
| Antialiasing | TSR; history at 200 % of output | [S] [CV] |
| Screen percentage | `r.ScreenPercentage` 100, resolution quality 100; desktop mode 1, whose meaning the page does not give, so the internal resolution of a new desktop game is **not settled** | [S] [CV] |
| Global illumination | Lumen | [S] [CV] |
| Reflections | Lumen | [S] [CV] |
| Shadows | Virtual Shadow Maps | [S] [CV], [VSM] |
| Hardware ray tracing for Lumen | **disagreement**: engine variable off [S] [CV]; new projects said to enable support for it [S] [LUMEN-FR, search summary] | |
| Scalability level | 3 = "Epic" for every group | [S] [CV] (`sg.*`) |
| Texture anisotropy | 8 | [S] [CV] |

## 4. Units and conventions

| Convention | Value | Source |
|---|---|---|
| Directional light | lux (direct normal illuminance) | [S] [UNITS] |
| Point, spot, rect | candela by default | [S] [UNITS], [CV] |
| Sky light, emissive | cd/m2; emissive is luminance before lighting | [S] [UNITS] |
| Manual exposure | 1 / 2^(EV100 + compensation); lens attenuation 0.78, so 1 cd/m2 is 1.0 at EV100 0 | [S] [AE], [CV] |
| Sign of compensation | scales by 2^comp [S] [AE]. The same page's formula puts it in the denominator, which contradicts this | |
| Aether exposure | 1 / (1.2 x 2^EV100) (`exposure_scale`, engine/render/src/view.cpp:45): 0.26 stops darker than Unreal at equal EV100 | [M] |
| Specular | 0.5, about 4 % reflectance | [S] [PBR] |
| Metallic | 0 | [S] [PBR] |
| Default base colour, roughness, emissive scale of an unassigned material | NF | |

## 5. Why people say Unreal looks good out of the box (opinion)

All of this is **opinion**; none of it is a measurement.

| Who | Claim |
|---|---|
| Engine blog (tool vendor) [S3] [ALGO] | The look comes mostly from defaults nobody changes: auto exposure, bloom on every pixel, vignette, motion blur, the default sky and fog, a neutral grade |
| Godot rendering maintainer [S3] [GODOT] | With matched lights and meshes the results are nearly the same; the differences are post-processing and effects |
| Another participant there [S3] [GODOT] | Godot had no tone mapping on where Unreal did, so shadow-to-highlight range differed |
| Unity forum user [S3] [UNITY] | Unreal looks good "straight out of the box" because its post effects are enabled by default |
| Lighting article [S3] [80LV] | Counterpoint: the default light values are not physical and need correcting by hand |

No credible source was found that isolates the share due to Lumen or to sky and fog. High-quality assets are also
often named; engine defaults cannot fix that, so the showcase scene needs good materials.

## 6. Gap table

`fast` is Aether's default mode (renderer.h:50) [M]. Weight is how much the gap changes a first impression [E].

| Feature | Unreal default | Aether today [M] | Missing | Objective test | Weight [E] |
|---|---|---|---|---|---|
| Starting scene | lit level with sky and floor | none; no light gives a black image (commands_render.cpp:217, `no_light`) | a default scene | new project renders non-black; grey card value as below | high |
| Exposure choice | auto | scene camera: fixed EV100 12 (components.h:36; `exposure`, commands_render.cpp:185; `find_camera`, viewer.cpp:256) | auto as camera default | same scene at 100,000 lux and 100 lux: card within +/- 3/255 | high |
| Exposure target | grey x 2^1 | grey card to 0.18, display 134/255 (`read_ev100`, renderer.cpp:969; `filmic`) | +1 stop, or a recorded reason not to | 18 % card, default sun and sky: displayed value equals the editor's render +/- 5/255 | high |
| Metering | scene luminance histogram | estimates incident light by dividing out albedo; drops darkest 10 % and brightest 5 % (display.slang:23) | a choice; Aether's keeps white rooms white, so matching differs by scene | white room and black room: compare EV100 and card value | medium |
| Adaptation | separate up and down speeds (values NF) | one exponential rate, 2.5 per second (renderer.cpp:1183) | up/down speeds | step the light 4 stops, time to within 0.1 EV | low |
| Tone curve | ACES-based, 0.88/0.55/0.26/0/0.04 | power 1.3 with shoulder; grey 0.18 to 0.24, 10 % channel mix (display.slang:41; image.cpp:51) | the published ACES-style curve | grey ramp -8 to +6 stops against reference points from editor renders | high |
| Local exposure | 0.8 / 0.8 | none | local exposure | indoor view with window: interior card rises, exterior clips less; flat scene unchanged | high outdoors-from-indoors, else medium |
| Bloom | on, all pixels | none | energy-conserving bloom | one bright pixel: sum of linear image unchanged +/- 1 % with bloom on; spread radius recorded | high at night, medium by day |
| Vignette | 0.4 | none | vignette | white field: corner/centre ratio equals the editor's | low-medium |
| Motion blur | on, 0.5 | none; off by default if it is ever built (the user, 2026-12-24) | an option, later | object at set speed: streak length in pixels | low for stills, medium in video |
| Lens flare | off | none | nothing | - | none |
| Grading | neutral | none | not needed for parity | - | low |
| Antialiasing | TSR | temporal pass for moving views, jittered average for captures (temporal.slang); no upscaling | upscaling; quality check | thin-line and moving-camera sequence against a supersampled reference | medium |
| Output | sRGB, 10-bit buffer | sRGB 8-bit with dither (display.slang:58) | nothing visible | gradient has no steps longer than N pixels | low |
| Diffuse GI | Lumen | `fast`: sky ambient dimmed by openness, no bounce (ambient.slang). `radiance`: traced diffuse GI (bounced.slang) | bounce light in the default experience | Cornell-style room against the reference path tracer | high indoors |
| Reflections | Lumen | `fast`: sky only, even indoors (ambient.slang). `radiance`: traced reflections of the scene (engine/render/src/reflected.h), without haze | reflections in `fast` | tests/render/reflection_test.cpp: a mirror shows what is behind the camera; golden ball against the path tracer | high in `fast` |
| Sun shadows | Virtual Shadow Maps | traced rays or maps, soft by sun size (direct_maps.slang) | nothing by design; check contact sharpness | penumbra width against distance x 0.0093 | low |
| Sky | atmosphere + real-time sky light | physical atmosphere, sun alone creates it (render_scene.cpp:230) | nothing | tests/render/sky_reference.py already covers it | low |
| Aerial perspective and height fog | fog in Basic level | none found in shaders | fog on surfaces | card at 10, 100, 1000 m moves toward sky colour | high outdoors |
| Clouds | volumetric | none | clouds or a cloudy environment map | visual only; sky irradiance stays energy consistent | medium outdoors |
| Environment map sky | supported | warns "not supported yet" (render_scene.cpp:210) | HDRI sky | white furnace with a constant map | medium |
| Default light values | 10 lux sun [S3] | sun 10,000 lx (components.h:71), sky 5,000 cd/m2 (components.h:110). A uniform 5,000 cd/m2 sky alone gives about 15,700 lx, more than the sun [E] | consistent pair | sky to sun ratio on level ground 0.16-0.22 (atmosphere.slang comment, IES clear sky) | high |
| Default material | specular 0.5 | base 0.8, roughness 0.5, metallic 0, f0 0.04 (components.h:53; brdf.slang) | base 0.8 is very bright for a floor | default surface under default light does not clip | medium |

**Aether's curve today** [M, computed from the formula in display.slang, neutral colours, exposed linear input in stops
around 0.18]. 8-bit display values: -4: 23, -3: 39, -2: 63, -1: 95, 0: 134, +1: 177, +2: 212, +3: 234, +4: 246, +6: 253.
Unreal's values at these points are **NF**: the documentation gives parameters, not the formula. Use the Academy's
published ACES output transform for the reference points instead (6.2, step 1); patches rendered in the editor could confirm them.
Judge the curve and the +1 stop together: ACES shows middle grey darker than our curve does, and the extra stop brightens
it again, so adding the stop to today's curve alone would overshoot [E, to be computed].

## 6.1 Proposed Aether defaults (all [E] unless marked; tune against editor renders)

| Item | Proposed |
|---|---|
| New scene | floor 100 x 100 m, sun, computed sky, one camera; no SkyLight entity (the sun creates the sky [M]) |
| Sun | 100,000 lux at the ground from overhead (top of the 32,000-100,000 lux range for direct sunlight [S3] [LUX]), elevation 35 degrees, 100 degrees to the left of the camera's view (so that things have a lit and a shaded side and their shadows show; chosen from six pictures), white above the air, 0.0093 rad |
| SkyLight component default | so that, with a computed sky, adding it changes nothing; do not keep a fixed 5,000 |
| Camera exposure | automatic by default; manual EV100 only when asked. Fallback manual value 15 |
| Compensation | +1 stop [S for Unreal's value], confirmed by the grey card test |
| Metered range | EV100 -6 to 18, so night stays darker than day (today -10 to 24) |
| Adaptation | 3 stops/s toward brighter scenes, 1 stop/s toward darker |
| Tone curve | ACES-based with slope 0.88, toe 0.55, shoulder 0.26, black clip 0, white clip 0.04 [S] |
| Local exposure | highlight 0.8, shadow 0.8, detail 1 [S] |
| Bloom | on, no threshold, energy conserving; a fraction of about 0.05 of the light spread. Unreal's 0.675 is not this unit |
| Vignette | 0.4 [S3]; our 0.85 is as strong [M], see below 6.3 |
| Motion blur | 0.5 (half the frame's motion), off in captures of still scenes |
| Lens flare, chromatic aberration, grain | off |
| Materials | keep metallic 0, f0 0.04, roughness 0.5; floor of the default scene base colour 0.18 |
| Fog | light height fog with aerial perspective; density to be read from the editor |
| Quality | `radiance` in the default scene once it holds 60 FPS; until then say which mode a picture uses |

## 6.2 Ordered work list (order by visual weight per effort [E])

1. Fix the target without an editor session (the owner's decision: work does not wait for one). Unreal documents its curve
   as matching ACES, and the Academy publishes ACES itself, so reference points come from the published transforms. An
   editor session, if the owner agrees to one later, only confirms the NF rows.
2. Default scene, automatic exposure as the camera default, consistent sun and sky values.
3. Tone curve and compensation; store reference images that fail the build when the look changes (backlog).
   tests/render/look_test.cpp makes pictures without checks and is skipped by default [M].
4. Bounce light in the default experience, then scene reflections.
5. Bloom, then local exposure.
6. Height fog and aerial perspective; then environment maps and clouds.
7. Vignette, upscaling and antialiasing quality. Motion blur only as an option: the one default of Unreal that the user does not want on.
8. Side-by-side showcase stills and video.

## 6.3 Is the clear sky bright enough?

It was judged too dull by eye: hardly brighter than the grey floor, and grey at the horizon. Measured, the brightness is right and
the grey was a real error, since corrected (shaders/atmosphere.slang). Do not change the sky's light by eye.

**Our sky** [M, nits, read from the renderer; a sun of 100,000 lux, looking 90 degrees to its side]:

| Elevation | 2 | 5 | 10 | 20 | 45 | 90 | horizon (2) to zenith | CIE clear sky, type 12 [CIE] |
|---|---|---|---|---|---|---|---|---|
| Sun 30 degrees high | 6108 | 5423 | 4066 | 2646 | 1586 | 1301 | 4.7 | 2.5 |
| Sun 60 degrees high | 7800 | 6782 | 5065 | 3381 | 2379 | 3166 | 2.5 | 1.1 |

Read before the sun was white above the air (see below), then multiplied in each channel by the change of its light, which is exact.
The zenith at 60 degrees was read again afterwards: 3166. The comparisons that follow used the values before, 0.5 to 1.8 % higher.

- **Against a real sky** [HDR sky measurements by Kider and others 2014, read off figure 7 of BRU]: at 24 directions more than 30 degrees
  from the sun, ours is 1.10 times as bright on average, from 0.87 to 1.32. It is not too dark. Twelve degrees above the horizon and away
  from the sun, the real one had 3,700 to 3,800 nits; a grey card (0.18) in the same sunlight has about 5,000.
- **Hosek and Wilkie's model** has 10,100 and 12,100 nits 2 degrees up [computed with the authors' code, turbidity 2.5; HW], but BRU finds
  that it "overestimates the measured values, by a large factor".
- **Sky to sun on level ground** [M]: 0.175 with the sun at 60 degrees. Photons through the same air give 0.173; the IES clear sky, an
  average of measured ones, has 0.176. Over the darker ground that we had before, it was 0.155, and 0.154 by photons.
- **Every order of scattering** [M]: tests/render/sky_photons.py follows photons through the same air. Before the correction we were
  15 % off (root mean square) and lacked 22 % of the blue up to 5 degrees above the horizon; [by sky_reference.py]; now 7 % and 9 %.
  sky_test.cpp fails without the correction. Its photons were followed over today's ground (albedo 0.40) on 2026-12-24.
- **Toward a low sun** [M]: that correction alone made the sky above a sun 2 degrees high 28 to 53 % too bright, because the narrow
  glow around the sun has to lose what is scattered forwards again. With that, 16 directions with the sun from 4 degrees below the
  horizon to 5 above it are at most 14 % off in red and green, and 24 % in blue, which sky_test.cpp allows with little to spare.
- **What blue is missing stays missing** (the lead's rule: the picture follows Unreal) [M, linear pictures without fog and clouds, per lux of the sun above
  the air, 2026-12-24]. Our sky lies between the photons' and Unreal's in all 38 directions that were compared, so more blue would lead away from
  Unreal. Photons were followed through Unreal's air (table in section 1), and our values brought to it with sky_reference.py. Less than the photons, in %:

  | sun, directions, height | blue to green: Unreal | ours | luminance: Unreal | ours |
  |---|---|---|---|---|
  | 35 and 38 degrees, 13, 1 to 5 up | 15 | 6 | 15 | 5 |
  | 35 and 38 degrees, 13, 8 up to the zenith | 15 | 5 | 12 | 6 |
  | 3 degrees, 8, 1 to 5 up | 33 | 17 | 20 | 5 |
  | 3 degrees, 4, 8 and 12 up | 19 | 7 | 16 | 6 |

**What the display does to it** [M, default scene, fast, 1280 x 720, luminance on the screen before the correction]: the sky 5 degrees up is
1.95 times as bright as at 20 degrees. The tone curve alone makes that 2.19, with local exposure and bloom it is 1.89.

**Why it still looks plain.** A sky without clouds has no detail. And a tinted sun tints the sky: the village's #fff1de took 27 % of its blue
and made it grey, although the air reddens sunlight by itself. Suns are white; `scene.validate` gives a hint about others.

**White is the sun above the air.** Until 2026-12-23 sunlight counted as white on the ground from overhead, which made everything
the air had touched too blue. `color` is now that above the air, as in Unreal, and `lux` still what reaches the ground from
overhead: 100,000 there are 120,820 above the air, and white sunlight from overhead arrives as (1.088, 0.989, 0.852) [M, 54 km].

**The air is the published one** (2026-12-23): Rayleigh, haze and ozone at 680, 550 and 440 nm from Hillaire, A Scalable and Production Ready Sky
and Atmosphere Rendering Technique, 2020, table 1: https://sebh.github.io/publications/egsr2020.pdf. Unreal's defaults are the same (section 1). Until then
our three channels were fitted to the spectrum (Rayleigh 7.182, 13.736, 32.225 and ozone 2.488, 1.794, 0, per 1000 km).

- **Why:** at dusk ours was yellow-green beside Unreal's orange and pink. The published air lets more red of a low sun through: sunlight on the ground
  with the sun 4 degrees up is 2.53:1:0.19 instead of 1.74:1:0.21, and the sky across from the sun 5 degrees up 1.02:1:0.74 instead of 0.83:1:0.77 [computed, 215 km].
- **By day** (sun 60 degrees up) sunlight goes from 1.05:1:0.87 to 1.10:1:0.86, as bright as before; the sky 18 to 44 degrees up gets 0.05 stops darker
  and more cyan, 0.47:1:2.23 instead of 0.55:1:2.16 at 30 degrees [computed, 215 km]. On the screen that is
  0.02 to 0.04 stops darker [M, clear sky, 1920 x 1080, radiance].
- **What it costs:** the fit was closer to the spectral calculation, 1.4, 1.3 and 2.0 % off in red, green and blue (root mean square). The published air is
  11.2, 2.4 and 1.7 % off: a tenth less red in the sky, and 4 % (sun at 60 degrees), 23 % (at 10) and 44 % (at 5) more in sunlight [computed, 54 km]. It is
  chosen for the look.
- **The ground below** was a second difference: Unreal's sky has one that sends back 0.40, ours had 0.18 (dry grass and soil). Since 2026-12-24 ours has 0.402: the sky is
  0.25 to 0.29 stops brighter. For the light in shadows see the next point.
- **Twilight** (sun 8 degrees below the horizon, clouds 0.4) [M, light in nits, 512 x 512, radiance and hardware Lumen]: ours glows higher in the west, 0.33 at 20 degrees up and 0.15 at 42, where
  Unreal has 0.098 and 0.043; straight up ours has 0.047 and Unreal 0.027. Measured skies straight up: 15.88 magnitudes per square arcsecond (V) at Paranal, 2600 m high, and 0.27 less in
  the Crimea, 600 m high (table 1 and section 5 of Patat, Ugolnikov and Postylyakov, 2006: https://arxiv.org/abs/astro-ph/0604128), so 0.048 and 0.062 cd/m2 [computed, 108000 x 10^(-0.4 V)].
  Ours is 0.03 to 0.4 stops below that, Unreal 0.8 to 1.2: the darker twilight is not the truer one. For the glow above the horizon a measured source is still missing. Nothing is changed.
- **Shadows against sunlit floor** [M, 2026-12-24, light in nits, 1920 x 1080 internal and output, radiance and hardware Lumen, Unreal at the exposure that it chooses by itself]:
  in the post's shade the grey floor of a new project has 607 nits in Unreal and 579 in ours, 0.07 stops less, mean of nine places under other clouds each time. Under a clear sky it has 435 and
  475, 0.13 stops more; our path tracer has 479 there, so ours stays. The cause is Unreal's gloss of rough ground ([validation.md](../architecture/validation.md), "The new project by day beside Unreal").
- **`SkyLight.diffuse` is 1: matte surfaces get all the light that the visible sky gives.** For some hours of 2026-12-24 it was 0.75. That was a mistake, and not a choice of looks. It was set so that open ground
  got the light that it had in pictures of Unreal's template, and those were taken at a fixed exposure at which Unreal cuts the rays of its bounced light. `r.Lumen.ScreenProbeGather.MaxRayIntensity` "clamps the
  maximum ray lighting intensity (with PreExposure)" [S: https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-console-variables-reference]. It is 10 in our editor [M; 40 on that page], which is 2,557 nits at our former -8 stops and 107,986 at
  the -13.4 that Unreal chooses there. Bright sky, clouds and sunlit sand are above the first and below the second. So Unreal's light in the shade by day was too low in every raw picture before that evening, and
  no such number is to be used; its sunlit floor moves by 0.05 to 0.06 stops. Pictures as shown on the screen had Unreal's own exposure and stay valid. The setting is still there, for a look with deeper shadows.
- **Our clear sky is bluer than Unreal's by default, and stays so** (decided 2026-12-24) [M, light in nits, 512 x 512 (ours, Radiance) and 256 x 256 (Unreal, hardware Lumen), internal = output, no clouds, no haze near the ground, the sun as strong and
  as white in both]. Side by side a player would see it: Unreal's default is a duller blue by day; with a low sun it is clearly greyer and its horizon a stronger yellow.
  The cause is light that was scattered more than once. Unreal keeps it in a small table and fills that from 2 directions by default, from 64 with its own switch for high quality,
  `r.SkyAtmosphere.MultiScatteringLUT.HighQuality` [S: https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-console-variables-reference]. Ours has always taken 64, and there is no setting for the other.
  Mean over 2 to 70 degrees up, looking across the sun. The third column is an addition to the comparison by default: Unreal with that switch on and 100 samples.

  | sun | ours against Unreal's default | ours against Unreal with the switch |
  |---|---|---|
  | 35 degrees up | 0.12 stops brighter, blue to green +14 % | 0.05 stops darker, -0.4 % |
  | 4 degrees up | 0.23 stops brighter, +23 % | 0.03 stops darker, -2 % |

  Against the default by height, sun at 35: 0.19 stops at 2 degrees up, 0.13 at 10, 0.07 at 45. The angle to the sun hardly matters. Air, ozone and ground are the same in both; our haze instead of theirs changes under 1 % with the sun at 35, a finer way of the sunlight
  (200 steps, not 10) about as little [computed; M]. In the gaps between clouds (sun at 38) ours is up to 0.19 stops brighter right above the horizon, 0.06 at 6 to 10 degrees and equal above that; blue to green is 4 to 9 % higher.
- **Which is nearer to a real sky:** in colour ours. Against photons through the same air, with every wavelength, Unreal's default has 27.5 % too little blue and ours 11 % (sun at 35). Against 12 clear scans at
  Mauna Loa, June 2017, 3402 m high (AERONET, calibrated within 5 %; sun 8 to 45 degrees up), the measured sky is between 3 % less and 7 % more blue against red than our method gives for that place, and 15 to 26 % more than the
  same method with 2 directions [computed with a ground of 0.1 and of 0.4]. In brightness neither wins: with a low sun the measured sky is 4 to 12 % darker than our method, the nearer one; with a high sun 14 to 28 % darker, and there 2 directions
  come closer.
- **Measured clear skies** (Granada, sun and view at many heights) have 3800 K to infinity and lie close to, but not on, the CIE
  daylight locus [abstract of GRA]. Its fit, y = -0.24770 + 2.72203 x - 2.77935 x^2, is known only from a search extract of the
  paper. Our sky before the published air, with the sun in its true colour, was within 0.0072 of that curve in y, the spectral calculation within 0.0071
  [computed, 20 directions].

**How bright a picture is shown** [M, beside Unreal 5.8.4 with hardware Lumen, session of 2026-12-23; radiance, 1920 x 1080 internal and
output in both]. Stops against Unreal, from the pictures as the screen shows them, so both tone curves are part of it. "Before" is
1280 x 720.

| | new project before | now | village by day before | now |
|---|---|---|---|---|
| ground in the sun | -0.55 | -0.03 | -0.51 | -0.17 |
| sky, 20 and 14 degrees up | -0.52 | +0.06 | -0.47 | -0.01 |
| sky, 10 degrees up | -0.68 | -0.20 | -0.57 | -0.16 |
| sky, 2 and 4 degrees up | -0.69 | -0.32 | -0.64 | -0.30 |
| ground in shadow | +0.22 | +0.98 | -0.01 | +0.66 |

- **Unreal's 0.4 of vignette is not ours** [M, 2026-12-24, radiance against Unreal 5.8.4, both by default, internal = output]. In its new project and in two views of
  Mossbell its corners are as dark as ours at 0.8 to 0.9 of a 35 mm lens; our 0.4 was half of that. So the default is 0.85. Pictures as a whole got 0.12
  stops darker by it, and automatic exposure makes up for that with 0.17 stops. The table is the median over the picture, and over its inner half,
  in stops against Unreal, of seven pictures (new project, Mossbell and the vault from three places each):

  | vignette, exposure | whole picture | inner half |
  |---|---|---|
  | 0.4, as metered | 0.00 | -0.12 |
  | 0.85, as metered | -0.12 | -0.16 |
  | 0.85, 0.20 stops more | +0.05 | +0.01 |

  0.17 lies between: +0.02 and -0.02 [E, interpolated].

- **Unreal's pictures here have local exposure off.** The settings of our comparison project were written by hand and lack two lines that a public
  project file has (https://huggingface.co/datasets/Ximaa/56/blob/main/Config/DefaultEngine.ini): `r.DefaultFeature.LocalExposure.HighlightContrastScale=0.8`
  and `ShadowContrastScale=0.8`, the values of [CV]. In its untouched starter level, areas darker or brighter than middle grey come no closer to it
  than the tone curve makes them, 0.00 of the stops between; 0.8 would take back 0.20 [M]. Ours takes back 0.2. So whatever compares finished pictures
  is touched: the tables of this section, the sky and the clouds in clouds.md, the vault, and the four pictures below. Light in nits is not.
  A project made by the editor itself is still to be rendered.
- **The curve lacked a gain of 1.45** [M]. Five even grey cards in Unreal 5.8.4 at a fixed exposure, bloom and local exposure off, 320 x 180; "exposed" is
  the light before the curve and before Unreal's default compensation of one stop, ours before the change:

  | exposed | 0.01 | 0.045 | 0.18 | 0.72 | 2.88 |
  |---|---|---|---|---|---|
  | Unreal shows, linear | 0.0054 | 0.0647 | 0.4015 | 0.8036 | 0.9712 |
  | ours showed | 0.0030 | 0.0356 | 0.2674 | 0.7238 | 0.9422 |
  | light that ours needs for the same | x 1.44 | x 1.45 | x 1.50 | x 1.41 | x 1.59 |
  | ours with 1.45 | 0.0055 | 0.0650 | 0.3906 | 0.8093 | 0.9665 |

  The number is our own measurement; Epic's public pages on exposure and on the tone mapper give no such gain [AE], [TM]. Pictures with automatic
  exposure hid it: `kBrighter` had been fitted to Unreal's pictures by day and held it already. It moved from there into the curve, so that a
  fixed exposure means the same in both engines. The five cards are to be repeated in a project made by the editor.
- **Unreal's rule** as documented (mean of the picture in stops, without the darkest and brightest 10 %) explains the exposure it chose in
  four pictures if grey comes out 0.61 to 0.73 stops above ours. Taking out a quarter of the albedo and 0.48 stops fits the same four to 0.11.
- **Where it was not fitted**: a very dark, a white and a black room, snow in the sun, a view with much sky and one with none, the
  village by day and at night, in both modes. All within half a stop of the former rule or Unreal's; the black room is the
  furthest, 0.48 brighter than before. Three slow pans have no step larger than the former rule had, or Unreal's.
- **Exposure is set by the sunlit ground and the sky.** Shadow is a difference of its own, which exposure cannot remove: on open ground it
  has 0.138 of the direct sun's light in Unreal and 0.149 in ours (linear, new project without clouds and haze, the post's shade). With the hazier air of before ours had 0.211 (village) [M]. Unreal's
  air holds 13 times less haze than that, which makes 0.73 stops [computed: its air should give 0.130, ours gave 0.215]. Until 2026-12-24 it said here that Unreal had 0.098 and that its sky light brings a
  quarter less than its own sky should. That was wrong: the picture was taken with the ray limit (6.3, `SkyLight.diffuse`).

**How clear the air is** [M, same scenes, sizes and modes as above, exposure as it is now]. Computed skies had a visual range of 54 km;
since 2026-12-23 the default is 215 km, by our formula what the haze of Unreal's default air gives. Stops are against Unreal, on the screen:

| | 54 km | 100 km | 215 km | Unreal |
|---|---|---|---|---|
| ground in shadow, new project | +0.99 | +0.76 | +0.59 | |
| ground in shadow, village by day | +0.67 | +0.29 | -0.01 | |
| shadow over sunlit, village, linear | 0.178 | 0.140 | 0.114 | (0.090) |
| shadow R:G:B, village, linear | 0.83:1:1.28 | 0.79:1:1.41 | 0.75:1:1.53 | (0.71:1:1.44) |
| sky 14 degrees up R:G:B, village, linear | 0.60:1:1.75 | 0.59:1:1.81 | 0.57:1:1.85 | 0.53:1:1.70 |
| contrast left at 1 and 3 km | 94, 85 % | 97, 93 % | 99, 97 % | |

- The two numbers in brackets are from a picture with the ray limit (6.3, `SkyLight.diffuse`): too dark, and the colour may be off as well. They say nothing about Unreal.
- Ground in the sun moves by 0.01 stops at most, and the sky's brightness stays within 0.25 of Unreal's.
- It costs blue: the sky moves away from Unreal's, which is greener. These numbers are from before the published air.
- **A limit missed in the evening, and accepted by the lead** [M, village, sun 3 degrees up, radiance mode, 1920 x 1080 internal and output, the
  screen's pictures in 40 x 22 blocks]: no block should be worse against Unreal than with 54 km by more than 0.3 stops; 16 of 880 are, by 0.42 at
  most, at the right edge. Against that 80 get better by more than 0.3, the mean distance falls from 0.22 to 0.20 stops, and sunlit ground
  comes to 0.271 where Unreal has 0.311 (0.195 before). At night no block is worse by more than 0.22.
- The shade of the evening is bluer than Unreal's, and was so before: R:G:B on the plaza 0.75:1:1.27, 0.86:1:1.15 with 54 km, Unreal 1.02:1:1.04 [M].
  Unreal's colour may have suffered from the ray limit as well; it has to be taken again before anybody looks for a cause.
- Such air is rare near the ground [E]: the measured clear skies above fit 54 km better. It is chosen for the look; `SkyLight.visual_range` sets another.
- In that air alone distant things hardly fade. Since 2026-12-24 a computed sky has the haze of Unreal's template near the ground [M, Unreal 5.8, Cascades,
  1920 x 1080, bloom off]: the darkest things at 16.6, 22.3, 28.9 and 37.0 m give 0.81, 0.83, 0.82 and 0.77 per km, the three channels within 2 %, and
  the sky 0.5 to 1 degree up gives a height of about 70 m. Ours: 0.8 per km, 70 m, whole from 75 m on.

## 6.4 Plan for clouds and environment maps

The thick layer (3) is built and on by default since 2026-12-23: [clouds.md](clouds.md), "In the engine". The rest is not.

Costs of others, how clouds enter the light, and what is built first: [clouds.md](clouds.md). It changes the order below: a spike of the
thick layer (3) comes first, and the thin one (1) is what remains if it is too dear.

In this order, each a patch of its own with a setting to switch it off. Costs are for 1920 x 1080 internal and output on the M4.

**1. A thin, high cloud layer.** Cirrus and small, high clouds in one sheet about 8 km up, which follows the curve of the earth to the
horizon, sunlit, drifting slowly. This is also how the makers of Horizon draw their high clouds: scrolling textures above the
volumetric ones [NUBIS].

- Shape: tiling noise, made once at the start, read at two scales that drift apart; `cover`, `height`, `wind`, `optical_depth`.
- Light: the sun through the sheet with a forward-peaked phase function, plus the light of the sky. Air in front of it comes from the
  tables that exist, so that it fades and turns bluish at the horizon by itself.
- Everything has to see the same clouds: background, reflections, sky light, sunlight on the ground. The panorama of the sky
  cannot hold them, because it is the same on both sides of the sun, so they need a map of their own (512 x 512 over the upper
  half, 2 MB), of which a small part is renewed in each frame. Only the background reads the noise at full sharpness.
- Shadows: large and soft, one read of the sheet where the sun's ray crosses it. A first version may leave them out and say so.
- Cost: 0.1 to 0.2 ms [E]: four texture reads in the pixels that show sky, one in lit pixels, and the map's share.
- Tests: `cover` 0 is today's picture byte for byte; light on the ground from sun and sky together changes as the sheet's
  transmittance says, within 3 %; nothing shimmers when it drifts; captures hold the clouds still, so averaging stays sharp.

**2. Environment maps.** `SkyLight.map` names an imported .hdr or .exr file; `intensity` and a rotation apply to it.

- It takes the place of the panorama, and everything behind that works as it does now: background, reflections by roughness, harmonics,
  sky for rays.
- The sun in such a picture is the hard part: a few pixels hold most of the light, which makes traced light noisy and shadows
  wrong. On import, take it out, put its direction and lux into a DirectionalLight that the user sees, and keep the sum of both the same.
- Cost: nothing in a frame [E: one read in place of another]; once at loading about what the sky costs now when the sun moves, 2.5 to
  3.7 ms [M]. 2048 x 1024 in rgb9e5 is 8 MB.
- Tests: a constant map passes the white furnace; light from a known map against its integral; sun plus the rest equals the original within 1 %.

**3. Volumetric clouds.** Thick cumulus, seen from below, lit through.

- Published costs: Frostbite 1.60 ms at 1080p and 0.91 ms at 720p on Xbox One, worst case, 3/5 of the screen covered, half resolution,
  16 samples [FROST]. Horizon: about 20 ms as first written, about 2 ms and 20 MB on PlayStation 4 after updating one pixel in 16 per
  frame and carrying the others over [NUBIS].
- Here: 0.5 to 1.5 ms [E, from the ratio of the machines' arithmetic; not reliable]. A spike has to measure it before any promise. It should
  stop if it needs more than 1 ms.
- Risks: ghosts and blur from carrying pixels over, at roofs and trees against the sky; shadows, light of the sky and air have to
  follow the clouds (both sources do that with extra maps); one more thing that changes traced light over time.

**Suggestion:** build 1, then 2. Decide about 3 after its spike. Put layer 1 into the default scene only if the picture is better with it.

## 7. Sources

E = https://dev.epicgames.com/documentation/en-us/unreal-engine

- [CV] E/unreal-engine-console-variables-reference
- [AE] E/auto-exposure-in-unreal-engine
- [TM] E/color-grading-and-the-filmic-tonemapper-in-unreal-engine
- [BLOOM] E/bloom-in-unreal-engine
- [UNITS] E/using-physical-lighting-units-in-unreal-engine
- [PBR] E/physically-based-materials-in-unreal-engine
- [BASICS] E/understanding-the-basics-of-unreal-engine
- [OWL] E/how-to-add-lighting-and-effects-to-a-scene
- [WP] E/world-partition-in-unreal-engine
- [SKYATM] E/sky-atmosphere-component-in-unreal-engine
- [VSM] E/virtual-shadow-maps-in-unreal-engine
- [LUMEN-FR] https://dev.epicgames.com/documentation/fr-fr/unreal-engine/lumen-global-illumination-and-reflections-in-unreal-engine
- [PY-PP] E/python-api/class/PostProcessSettings; [PY-EXP] .../CameraExposureSettings; [PY-DL] .../DirectionalLightComponent; [PY-VC] .../VolumetricCloudComponent
- [CIE] ISO 15469:2004 / CIE S 011, relative luminance of 15 skies; its parameters as in https://colour.readthedocs.io/en/latest/generated/colour.phenomena.SkyType_CIE2003.html
- [BRU] Bruneton, A Qualitative and Quantitative Evaluation of 8 Clear Sky Models, 2017: https://arxiv.org/abs/1612.04336
- [GRA] Hernandez-Andres, Romero and Lee, Colorimetric and spectroradiometric characteristics of narrow-field-of-view clear skylight in Granada, Spain, 2001: https://opg.optica.org/josaa/abstract.cfm?uri=josaa-18-2-412
- [HW] Hosek and Wilkie, An Analytic Model for Full Spectral Sky-Dome Radiance, 2012: https://cgg.mff.cuni.cz/projects/SkylightModelling/
- [NUBIS] Schneider, The Real-time Volumetric Cloudscapes of Horizon Zero Dawn, SIGGRAPH 2015: https://www.advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf
- [FROST] Hillaire, Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite, SIGGRAPH 2016, table 4: https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016_pbs_frostbite_sky_clouds.pdf
- [ALGO] https://store.algosyntax.com/blog/get-rid-of-the-unreal-look/
- [WOLD] https://worldofleveldesign.com/categories/ue5/recreate-map-template-disable-auto-exposure.php
- [80LV] https://80.lv/articles/breakdown-the-science-of-lighting
- [OWL-L] https://knowledge.offworld.live/en/articles/6679861-post-process (search summary only)
- [GODOT] https://github.com/godotengine/godot-proposals/discussions/14831 (Godot's tracker)
- [UNITY] https://discussions.unity.com/threads/why-does-hdrp-enable-a-lot-of-crap-by-default-now-like-ambient-occlusion-and-motion-blur.857422/
- [LUX] https://en.wikipedia.org/wiki/Lux

[BASICS], [WP], [VSM] and [LUMEN-FR] were read only as search summaries; check them before relying on them.

Line numbers were read while other work was in progress; use the function names if they have moved.

## Light to the screen, measured on cards (2026-12-24)

[M: Unreal 5.8.4 on this Mac, default film settings, bloom, vignette, grain and local exposure off, exposure fixed; 16 colours at 16
strengths of a stop each, from 8 below middle grey to 7 above; medians of 40 x 40 pixels. Each set was shown four times: by default, with
Blue Correction 0, with Expand Gamut 0, with both 0. The linear picture of the same cards is within 1.1 % of what was asked for.]

| against | set | mean of 255 | worst |
|---|---|---|---|
| our curve until now, with its gain of 1.45 | default | 4.66 | 119 |
| ACES' published steps with our curve, nothing else fitted | both 0 | 0.54 | 5.8 |
| the same with 0.6 of the published blue cure | Expand Gamut 0 | 0.59 | 19.6 |
| with the step towards wider primaries instead | Blue Correction 0 | 0.73 | 13.2 |
| all steps as in the shader | default | 0.71 | 14.4 |

The worst are magenta, green and cyan at full strength (14.4, 13.4 and 8.9); every other colour is within 6 of 255.

Checked on eight pictures that took no part (Mossbell, Cascades, starter, vault; 1920 x 1080, hardware Lumen, brightness solved for
each block, so that only hue and saturation are judged): the median hue of blue is within 0.7 degrees, of green within 1.4, of orange
within 0.9; saturation is within 3 of 100, but orange in Cascades is 8 less saturated. Our curve until now was 3.5 degrees off in
Mossbell's blue and green, and 1.8 in the vault's orange.

Epic's documentation names both settings and what they are for, not how they work [S: Color Grading and the Filmic Tonemapper]. The blue
cure is the Academy's `LMT.Academy.BlueLightArtifactFix`, at the setting's default of 0.6 [R]. It is undone after the curve, as one undoes
a working matrix of one's own; both ways were tried, and the cards decided. The step towards wider primaries is ordinary saturation,
(max - min) / max, times a response curve of brightness, y^3 / (y^3 + 0.0145). It was picked among eight plain forms by its fit to the
cards; its constants were fitted together with the curve.

## Automatic exposure, measured on panels (2026-12-24)

[M: Unreal 5.8.4 on this Mac, project defaults, 480 x 270, linear, after 420 pictures of adaptation; 21 glowing panels, one per camera.] The
light that Unreal took each for is 0.36 (middle grey and one stop of compensation) over the factor it had chosen.

| panel | taken for, nits | says |
|---|---|---|
| 100 nits all over | 101 | the target is 0.18 x 2 |
| half 12.5, half 800 | 99 | mean in stops |
| 8 % at 25600, or 8 % at 0.4, the rest 100 | 101, 100 | a tenth is left out at both ends |
| a quarter at 1600, in the middle or in the corners | 168, 167 | no place counts more |
| 40 % black, or at EV100 -10, or -7; the rest 100 or 1 | the rest | what is dark does not count |
| 40 % at EV100 -5, the rest 1 nit | 0.13 | but from there on it does |
| 100 nits luminance in red, green, blue | 154, 47, 464 | brightness is a third of each channel: 0.33, 0.34, 0.34 |

The documented settings [S: Auto Exposure; read back: 10 and 90 %, -10 to 20, compensation 1] with these answers give all grey panels to 0.03 stops.
On Unreal's own metered pictures, which had no part in it, stops by which Unreal's exposure lies above the rule's:

| dark end | vault above | vault eye | starter, new project | starter, lit like ours | Mossbell | its light white | Cascades | its light white |
|---|---|---|---|---|---|---|---|---|
| EV100 -7 | 0.16 | 0.00 | -0.01 | 0.01 | 0.06 | 0.04 | 0.02 | 0.02 |
| **-6** | 0.04 | 0.00 | -0.01 | 0.01 | 0.06 | 0.04 | 0.02 | 0.02 |
| -5 | -0.21 | 0.00 | -0.01 | 0.01 | 0.06 | 0.04 | 0.02 | 0.02 |
| -7, with luminance | 0.41 | 0.21 | 0.07 | 0.03 | 0.04 | 0.08 | 0.01 | 0.04 |

Two vault views and two starters of another day (hardware Lumen, flames that glow) gave the same numbers to 0.01. Only the dark end comes from
a picture, the vault from above; without it the panels alone leave that one view 0.16 to -0.21 open and all others where they are.
Before, a quarter of each surface's albedo was taken out and 0.48 stops were fitted to four pictures; both are gone.
