// Generated from the engine's schemas by script.types. Do not edit.

type Vec3 = [number, number, number];
type Quat = [number, number, number, number];
type EntityId = string;
type Angle = number | { deg: number } | { rad: number };
type Rotation = Quat | { deg: Vec3 } | { rad: Vec3 };
type Color = Vec3 | { srgb: string };

// A run repeats: Math.random has a seed of the run, Date tells the time of the simulation, there is no performance.
// Entities with one file share its variables; those outside state begin anew when the file is saved.

/** Components as read and written through an entity. Lengths in metres, angles in radians. */
interface Components {
  /** Path segment of the entity */
  Name: {
    /** Unique among siblings; no '/' */
    value: string;
  };
  /** Placement relative to the parent */
  Transform: {
    /** Translation (m) [-1e+09 to 1e+09] */
    position: Vec3;
    /** Unit quaternion [x,y,z,w] */
    rotation: Quat;
    /** Per-axis scale [-1e+06 to 1e+06] */
    scale: Vec3;
  };
  /** A viewpoint looking along -Z */
  Camera: {
    /** Camera projection */
    projection: "perspective" | "orthographic";
    /** Vertical field of view (rad) [0.01 to 3.1] */
    fov_y: number;
    /** Orthographic view height (m) [0.001 to 1e+06] */
    ortho_height: number;
    /** Near clip distance (m) [1e-04 to 1e+06] */
    near_plane: number;
    /** Far clip distance (m) [0.001 to 1e+09] */
    far_plane: number;
    /** Keep exposure_ev100. Otherwise exposure follows the light */
    manual_exposure: boolean;
    /** Used with manual_exposure: about 15 in sunlight, 5 in a lit room, 1 in a lit street at night (EV100) [-20 to 30] */
    exposure_ev100: number;
    /** How much darker than day automatic exposure shows night. 0: as bright as day, 1: a street under lamps by a stop, moonlight by three. -1: 1 in scenes with the sky of a sun, 0 in those without, such as a dungeon [-1 to 1] */
    night_darkness: number;
    /** Preferred camera for rendering */
    active: boolean;
  };
  /** Draws a mesh */
  MeshRenderer: {
    /** Mesh asset reference */
    mesh: string;
    /** Material asset reference */
    material: string;
    /** Whether it is there; false takes it out of the picture and the light */
    visible: boolean;
    /** false: the camera looks through it, but it still blocks and reflects light, for the near walls and the roof of a room seen from outside */
    camera_visible: boolean;
    /** false: only the camera sees it. It casts no shadow, whatever cast_shadows says, gives and reflects no light, hides no sky and shows in no mirror, for rings under figures, outlines, ghosts, guides and grids. Light still falls on it */
    light_visible: boolean;
    /** Drawn only where nothing else is, in place of the sky, as if infinitely far away: the mesh lies around the camera wherever that goes, so of its place only rotation and scale count, and the scale is not seen. For painted mountains and horizons. It is always drawn as Material.unlit, from both sides, and never cut off. The sky goes on lighting the scene and showing in mirrors, and exposure goes by the sky that is hidden; no light meets the backdrop. Its triangles are drawn in the order of the mesh, so put the farthest first; of several backdrops the largest is drawn first */
    backdrop: boolean;
    /** Whether it casts shadows */
    cast_shadows: boolean;
  };
  /** Metallic-roughness surface parameters */
  Material: {
    /** Linear RGB albedo [0 to 1] */
    base_color: Vec3;
    /** 0 dielectric, 1 metal [0 to 1] */
    metallic: number;
    /** Perceptual roughness [0 to 1] */
    roughness: number;
    /** Linear RGB [0 to 1] */
    emissive_color: Vec3;
    /** Emitted luminance (cd/m2) [0 to 1e+09] */
    emissive_nits: number;
    /** false: looks bright but lights nothing, for the glass of a lamp that has a light of its own */
    emissive_lights: boolean;
    /** 1 is opaque [0 to 1] */
    opacity: number;
    /** Texture asset reference; multiplies base_color. asset:tiles is built in, for ground: tiles of 1 m in the world, whatever the mesh's size, so they slide over an object that moves; reflections show their mean colour, no joints */
    base_color_texture: string;
    /** Texture asset reference */
    normal_texture: string;
    /** Texture asset reference, glTF channel layout */
    metallic_roughness_texture: string;
    /** Texture asset reference; multiplies emissive_color */
    emissive_texture: string;
    /** How opacity and the base colour texture's alpha are used: ignored; tested against alpha_cutoff; or blended, for glass and thin cloth: opacity is how much of the surface's own colour shows, its reflection stays. A window: opacity 0.1, roughness 0 */
    alpha_mode: "opaque" | "mask" | "blend";
    /** In mask mode, alpha below this is not drawn [0 to 1e+06] */
    alpha_cutoff: number;
    /** Draw and light back faces */
    double_sided: boolean;
    /** The picture shows base_color, times vertex colours and base_color_texture, as exactly that colour, day and night: no light, fog, exposure or tone curve changes it, only the camera's vignette. 1 is the screen's white at any exposure and nothing is brighter; a glow is for the mesh to draw, as with the alpha of its vertices. It does not bloom, and the exposure takes no notice of it. For maps, markers, signs and drawn backgrounds. alpha_mode, opacity and the alpha of vertices work as ever. Other surfaces meet it as matt, of its base_color: it casts shadows and reflects light, but gives none; MeshRenderer.light_visible false ends that too. Roughness, metallic, emissive, the normal texture, clear_depth and layers have no effect */
    unlit: boolean;
    /** Above 0 the surface is like water: it mirrors, and what lies below shows through, tinted by how much water is in between. The value is how far one sees into it, until 2 % of the contrast is left: 0.5 in a murky pond, 5 in a lake, 30 in a clear sea. base_color is then the colour that deep water takes on; roughness, metallic, opacity and textures have no effect. Lay a flat mesh of its own over the ground below (m) [0 to 10000] */
    clear_depth: number;
    /** With clear_depth: height of the waves, about 25 times as long as they are high: 0.01 in a basin, 0.05 on a pond, 0.3 on a lake. They move while the simulation runs (m) [0 to 100] */
    wave_height: number;
    /** Only acts on water, that is with clear_depth above 0; on any other surface it does nothing. How densely foam covers the water at the shore and around what stands in it, as far as it is less deep than five times wave_height. 0 is none, 0.3 a soft rim, 1 is white [0 to 1] */
    foam: number;
    /** Ground of up to 8 kinds in one material, painted pixel by pixel with ragged borders, fine grain, rock bands and bumps: [{kind: grass|earth|rock|sand|snow}] is enough and looks right. Each may also set base_color and second_color (linear [r,g,b]; broad soft patches run between them), roughness, scale (metres across a patch), grain, strata, bump, patches (0 to 1), emissive_color, emissive_nits. How much of which a place is comes from the mesh's vertices: mesh.set layer_weights, one number per layer and vertex; without them it is all of the first layer. The pattern lies in the mesh's own coordinates, so it moves with the mesh, and pieces of one ground must share them: pieces placed by their transforms show seams. Vertex colours multiply. base_color, textures, metallic and opacity of the material are not used with layers. patches lays lighter and darker, warmer and cooler areas a few metres across over a layer, and small tufts where it has no bands, so that it looks less uniform and keeps its colour on average; grass and rock bring 0.8, the other kinds and a layer with only a base_color 0 */
    layers: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** With layers: how ragged their borders are, 0 straight along the weights [0 to 1] */
    border: number;
    /** Only acts on water, that is with clear_depth above 0. How fast it flows. Level water runs towards rising V of the mesh's texture coordinates, which so lead a river round its bends, and takes waves and foam along. Where the mesh is steeper than 45 degrees water falls, however V runs, as a sheet of white streaks. There this is the speed at the upper edge only: below it gravity makes it faster, by itself. foam then says how white it is at its foot; any water that it falls into foams and ripples there. U has to run from 0 to 1 across a sheet that falls. 0 is still, 0.3 a slow river, 1.5 a brook. Where V is the same all over a mesh, level water stays still, and the scene's issues say so (m/s) [-100 to 100] */
    flow: number;
  };
  /** Sun-like light along -Z */
  DirectionalLight: {
    /** Linear RGB. Leave it white for the sun: a computed sky takes it as the colour above the air, which already reddens sunlight, and a tint colours the sky as well [0 to 1] */
    color: Vec3;
    /** Illuminance on a facing surface; the sun has about 100000. Where the sky is computed (no SkyLight.nits), the strongest light is its sun, and lux is what it delivers to the ground from overhead, 82 % of what it has above the air: lower down the air dims and reddens it, to nothing as it sets (lx) [0 to 1e+07] */
    lux: number;
    /** Apparent size, for soft shadows (rad) [0 to 3.1415927] */
    angular_diameter: number;
    /** Whether it casts shadows */
    cast_shadows: boolean;
    /** How much of this light drifting clouds take where they are; 0: no cloud shadows. They cover the share of the ground that SkyLight.cloud_cover says (0.16 without a SkyLight), so the ground gets on average 1 - cloud_shadow_strength * cloud_cover of the light. Skylight and the sun's disk stay as they are [0 to 1] */
    cloud_shadow_strength: number;
    /** The width of a patch of cloud shadow; 20 suits a board of 20 to 50 m. They drift with the sky's wind, a width in 84 s, and repeat every ten widths (m) [1 to 10000] */
    cloud_shadow_size: number;
  };
  /** Light emitting in all directions */
  PointLight: {
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** Luminous flux (lm) [0 to 1e+09] */
    lumens: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range: number;
    /** Radius of the emitter, for soft shadows (m) [0 to 1000] */
    source_radius: number;
    /** Whether it casts shadows */
    cast_shadows: boolean;
    /** A picture that the lamp throws, such as a lantern's cut-outs: its RGB times color says what gets through, and lumens count without it. It lies round the lamp as a map of the world: the middle looks along -Z, the top row up (+Y), and it turns with the entity. RectLight and DirectionalLight have no pattern. 1024x512 is plenty */
    pattern: string;
  };
  /** Cone of light along -Z */
  SpotLight: {
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** Flux emitted by the cone: peak candela = lumens / (2 pi (1 - (cos inner_angle + cos outer_angle) / 2)) (lm) [0 to 1e+09] */
    lumens: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range: number;
    /** Radius of the emitter, for soft shadows (m) [0 to 1000] */
    source_radius: number;
    /** Full-intensity half-angle (rad) [0 to 1.55] */
    inner_angle: number;
    /** Cutoff half-angle (rad) [0.001 to 1.55] */
    outer_angle: number;
    /** Whether it casts shadows */
    cast_shadows: boolean;
    /** A picture that the lamp throws, such as a window's bars: its RGB times color says what gets through, and lumens count without it. It fills the square round the cone, as seen from the lamp: right is +X, up +Y, and it turns with the entity. RectLight and DirectionalLight have no pattern. 512x512 is plenty for a window */
    pattern: string;
  };
  /** Rectangular area light */
  RectLight: {
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** Surface luminance (cd/m2) [0 to 1e+09] */
    nits: number;
    /** Size along local X (m) [0.001 to 10000] */
    width: number;
    /** Size along local Y (m) [0.001 to 10000] */
    height: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range: number;
    /** Emit from both faces */
    two_sided: boolean;
    /** Whether it casts shadows */
    cast_shadows: boolean;
  };
  /** Light from the surrounding environment. A computed sky has a light blue haze near the ground by default, from 15 m from the camera on and whole from 75 m: far things fade in it, and it lies where the scene has no ground. A HeightFog replaces it; one with density 0 removes it */
  SkyLight: {
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** Factor on the light of the sky, computed or uniform; 0 turns it off [0 to 1e+06] */
    intensity: number;
    /** 0: the computed sky that the strongest DirectionalLight makes, which is there without a SkyLight too. More: a uniform sky of this luminance in its place (cd/m2) [0 to 1e+09] */
    nits: number;
    /** Environment map asset reference */
    environment: string;
    /** Rotation about +Y (rad) [-6.2831855 to 6.2831855] */
    yaw: number;
    /** How clear the air of the computed sky is: the distance at which 2 % of the contrast is left near the ground. 20000 in haze, 54000 on a slightly hazy day, 215000, the default, in very clear air, 285000 and more without any haze. Less makes the sky whiter, shadows brighter and a low sun weaker; for fog near the ground add a HeightFog (m) [5000 to 3e+05] */
    visual_range: number;
    /** The share of the computed sky that clouds cover: 0 none, 0.16, the default, scattered heaps, 0.5 half of it, 1 all. They drift with the simulation, light the scene as a part of the sky and are seen in reflections; for their shadows on the ground see DirectionalLight.cloud_shadow_strength [0 to 1] */
    cloud_cover: number;
    /** How much of the light of the visible computed sky falls on matte surfaces, so how bright shadows are by day. 1, the default, is what the visible sky really gives; less makes shadows deeper than that. Mirrors, water and gloss always show the sky as the eye sees it. A uniform sky (nits) always gives all of its light [0 to 4] */
    diffuse: number;
  };
  /** Fog or haze over the whole scene, densest at the height of its entity and below. The sun and the sky light it; lamps do not yet, and nothing casts shadows into it. It replaces the light blue haze near the ground that a computed sky has by default, from 15 m from the camera on; density 0 removes that haze and adds nothing */
  HeightFog: {
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** Distance at which 2 % of the contrast is left, at the height of the entity: 20000 on a clear day, 5000 in haze, below 1000 in fog (m) [1 to 1e+06] */
    visual_range: number;
    /** Height above the entity over which the density falls to 37 % (m) [1 to 1e+06] */
    falloff: number;
    /** What is nearer to the camera stays clear, so that rooms do; 0 for thick fog (m) [0 to 1e+06] */
    start: number;
    /** Factor on the density that visual_range gives. 0: no fog, and none of the haze that a computed sky has by default; the clear air of the sky before distant things stays, see aerial_perspective [0 to 1000] */
    density: number;
  };
  /** Haze in a room or mist over water: fills a box or a ball as large as the entity's scale. The sun, lamps with their shadows, and in radiance mode the light around light it. Reflections and bounced light do not have it. At most 32 are drawn at once */
  FogVolume: {
    /** sphere: the ball that fits into the box */
    shape: "box" | "sphere";
    /** Linear RGB [0 to 1] */
    color: Vec3;
    /** How far one sees in it, until 2 % of the contrast is left: 40 is light haze in a hall, 10 heavy, 2 the spray of a waterfall (m) [0.05 to 1e+06] */
    visual_range: number;
    /** How much of the way from its surface to its middle it takes to reach its density. 0: a sharp edge [0 to 1] */
    softness: number;
    /** 0: even, 1: torn into puffs. It is as dense as without on average [0 to 1] */
    noise: number;
    /** Size of the largest puffs (m) [0.01 to 10000] */
    noise_size: number;
    /** How the puffs drift, in the world, while the simulation runs. The volume stays (m/s) [-1000 to 1000] */
    wind: Vec3;
  };
  /** Many small things that come out of the entity while the simulation runs: embers over a torch, drops, dust, leaves. They go with the entity, its scale does not change them, and without a simulation they stand still as if they had always run. They light nothing, cast no shadow, and mirrors do not show them. A scene has at most 16384 at once, counted as rate times lifetime */
  Particles: {
    /** How many are born per second. Another rate deals all of them anew (1/s) [0 to 20000] */
    rate: number;
    /** Each lives 0.7 to 1.3 times this (s) [0.01 to 600] */
    lifetime: number;
    /** Size of the box around the entity in which they start (m) [0 to 10000] */
    area: Vec3;
    /** With which they start, in the entity's space (m/s) [-1000 to 1000] */
    velocity: Vec3;
    /** The most that one starts off that way: {"deg":20}; {"deg":180} is all around (rad) [0 to 3.1415927] */
    spread: number;
    /** 1 falls as everything does, below 0 rises [-10 to 10] */
    gravity: number;
    /** How fast they flutter to and fro (m/s) [0 to 100] */
    turbulence: number;
    /** Across, at birth. Each shrinks to 0 over its life (m) [1e-04 to 100] */
    size: number;
    /** Linear RGB of its light, or of its surface with emissive_nits 0 [0 to 1] */
    color: Vec3;
    /** How bright they glow. 0: they are matt, and lamps, sun and the light around them light them (cd/m2) [0 to 1e+09] */
    emissive_nits: number;
    /** Each is drawn as long as the way it goes in this time, and as much fainter, as on a photograph exposed that long (s) [0 to 1] */
    stretch: number;
  };
  /** Makes the entity solid, or with sensor a region that reports what is in it. Sizes are multiplied by the entity's scale, so the defaults fit the built-in meshes */
  Collider: {
    /** mesh: the triangles of an asset; a dynamic body takes their convex hull */
    shape: "box" | "sphere" | "capsule" | "mesh";
    /** box: full extent (m) [0 to 1e+05] */
    size: Vec3;
    /** sphere and capsule (m) [0.01 to 10000] */
    radius: number;
    /** capsule: from end to end, along Y (m) [0.01 to 10000] */
    height: number;
    /** Of the shape from the entity (m) [-1e+05 to 1e+05] */
    offset: Vec3;
    /** 0 slides like ice [0 to 2] */
    friction: number;
    /** How much it bounces [0 to 1] */
    restitution: number;
    /** Nothing bumps into it */
    sensor: boolean;
    /** shape mesh: the mesh; empty: the MeshRenderer's */
    mesh: string;
    /** Physics layer; empty: default */
    layer: string;
    /** Names of the layers it meets, separated by spaces; empty: all. Two meet if each mask has the other's layer */
    mask: string;
  };
  /** Lets an entity with a Collider move: fall and be pushed, or with kinematic follow its Transform and push */
  RigidBody: {
    /** Weight (kg) [0.001 to 1e+06] */
    mass: number;
    /** Moved only by its Transform: a door, a lift */
    kinematic: boolean;
    /** 1 falls as everything does [-10 to 10] */
    gravity_scale: number;
    /** Slows movement [0 to 1] */
    linear_damping: number;
    /** Slows turning [0 to 1] */
    angular_damping: number;
    /** Looks along its way, so that a fast small thing does not pass through walls */
    continuous: boolean;
  };
  /** An upright capsule that walks and jumps, centred on the entity; sim.move says where to. The entity's scale does not change it */
  CharacterController: {
    /** Of the capsule (m) [0.05 to 10] */
    radius: number;
    /** From end to end (m) [0.1 to 20] */
    height: number;
    /** At most (m/s) [0 to 100] */
    speed: number;
    /** Upwards at the start of a jump (m/s) [0 to 100] */
    jump_speed: number;
    /** What it climbs without jumping (m) [0 to 2] */
    step_height: number;
    /** Steepest ground it stands on (rad) [0 to 1.5] */
    max_slope: number;
    /** Against dynamic bodies (N) [0 to 1e+05] */
    push_force: number;
    /** Physics layer; empty: default */
    layer: string;
    /** Layers it meets; empty: all */
    mask: string;
  };
  /** Plays the clips of an imported model on the skinned meshes and Sockets below the entity while the simulation runs. Set clip to change over smoothly; the engine never writes this component */
  Animator: {
    /** models/knight.glb#animation/Idle, also from another file whose joints have the same names; empty: the pose in the file */
    clip: string;
    /** 1 as authored, 0 stands still, below 0 backwards [-100 to 100] */
    speed: number;
    /** false: it plays once and stays at the end */
    loop: boolean;
    /** Where in the clip it starts, and what is shown without a simulation. Setting it anew jumps there (s) [0 to 1e+05] */
    time: number;
    /** How long going over from the clip before takes (s) [0 to 60] */
    blend_time: number;
    /** Another number than before plays the clip again from time, within blend_time. The number itself means nothing. animator.play counts it [0 to 1e+06] */
    restart: number;
    /** [{clip, time, name}]: the script of this entity hears on_message(name) each time the clip it names passes that second */
    events: { clip: string; time: number; name: string }[];
    /** Up to 4 slots over the clip, in order: [{clip, from, weight, speed, loop, time, blend_in, blend_out, restart, additive, reference: {clip, time}}]. from: a joint; it and all below are moved. {} is an empty slot. animator.play with layer writes it */
    layers: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
  };
  /** Goes with a joint of the nearest Animator above, which sets this entity's Transform. Put what a figure holds or wears below it */
  Socket: {
    /** Name of the joint, such as handslot.r */
    joint: string;
  };
  /** Plays a sound while the simulation runs, from where the entity is */
  AudioSource: {
    /** Project path of a wav, mp3, flac or ogg file, or built in: asset:step, hit, door, coin, click, whoosh, explosion, fire */
    clip: string;
    /** 1: as in the file [0 to 4] */
    volume: number;
    /** Also the speed [0.25 to 4] */
    pitch: number;
    /** Over and over, without a gap */
    loop: boolean;
    /** Starts when the run first sees it */
    autoplay: boolean;
    /** Heard from its place; false: the same everywhere, as music */
    spatial: boolean;
    /** Full volume up to here, then it falls by the inverse law (m) [0.01 to 1e+05] */
    min_distance: number;
    /** Silent from here on; it fades over the last fifth (m) [0.01 to 1e+05] */
    max_distance: number;
    /** Another number than before plays the clip again from its start. The number itself means nothing [0 to 1e+06] */
    restart: number;
  };
  /** The sounds are heard from here; without one, from the camera. Of several, the one with the lowest ID */
  AudioListener: {
  };
  /** Game logic: a TypeScript file of the project, run while the simulation runs */
  Script: {
    /** Path within the project, e.g. scripts/door.ts */
    file: string;
    /** Values for the parameters the script declares; those left out keep their defaults */
    params: Record<string, number | boolean | string | Vec3>;
  };
  /** Voxel ground with caves and overhangs, made from a list of strokes; terrain.add appends to it */
  Terrain: {
    /** Lowest corner of its bounds, from the entity's position (m) */
    min: Vec3;
    /** Highest corner (m) */
    max: Vec3;
    /** Distance between samples; 0.5 shows things of 1 m and more (m) [0.25 to 2] */
    cell: number;
    /** Another number: other noise on rough strokes and other mottling [0 to 1e+06] */
    seed: number;
    /** [{name, color: [r,g,b], color2?, roughness?, emissive?, kind?, scale?, grain?, strata?, bump?, patches?}], at most 16. kind (grass, earth, rock, sand or snow) paints it pixel by pixel as Material.layers does, and brings colours of its own; so do scale, grain, strata, bump and patches */
    materials: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** [{op: add|subtract|smooth|paint|flatten|erase, shape: {kind: ground|box|sphere|path|hill|prism|trench, ...}, material?, blend?, rough?, seed?, strength?, tag?}], applied in order */
    strokes: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** false: it is only seen */
    collide: boolean;
    /** Collision layer */
    layer: string;
  };
}
/** Components as commands take them. */
interface ComponentsInput {
  /** Path segment of the entity */
  Name?: {
    /** Unique among siblings; no '/' */
    value?: string;
  };
  /** Placement relative to the parent */
  Transform?: {
    /** Translation (m) [-1e+09 to 1e+09] */
    position?: Vec3;
    /** Unit quaternion [x,y,z,w] */
    rotation?: Rotation;
    /** Per-axis scale [-1e+06 to 1e+06] */
    scale?: Vec3;
  };
  /** A viewpoint looking along -Z */
  Camera?: {
    /** Camera projection */
    projection?: "perspective" | "orthographic";
    /** Vertical field of view (rad) [0.01 to 3.1] */
    fov_y?: Angle;
    /** Orthographic view height (m) [0.001 to 1e+06] */
    ortho_height?: number;
    /** Near clip distance (m) [1e-04 to 1e+06] */
    near_plane?: number;
    /** Far clip distance (m) [0.001 to 1e+09] */
    far_plane?: number;
    /** Keep exposure_ev100. Otherwise exposure follows the light */
    manual_exposure?: boolean;
    /** Used with manual_exposure: about 15 in sunlight, 5 in a lit room, 1 in a lit street at night (EV100) [-20 to 30] */
    exposure_ev100?: number;
    /** How much darker than day automatic exposure shows night. 0: as bright as day, 1: a street under lamps by a stop, moonlight by three. -1: 1 in scenes with the sky of a sun, 0 in those without, such as a dungeon [-1 to 1] */
    night_darkness?: number;
    /** Preferred camera for rendering */
    active?: boolean;
  };
  /** Draws a mesh */
  MeshRenderer?: {
    /** Mesh asset reference */
    mesh?: string;
    /** Material asset reference */
    material?: string;
    /** Whether it is there; false takes it out of the picture and the light */
    visible?: boolean;
    /** false: the camera looks through it, but it still blocks and reflects light, for the near walls and the roof of a room seen from outside */
    camera_visible?: boolean;
    /** false: only the camera sees it. It casts no shadow, whatever cast_shadows says, gives and reflects no light, hides no sky and shows in no mirror, for rings under figures, outlines, ghosts, guides and grids. Light still falls on it */
    light_visible?: boolean;
    /** Drawn only where nothing else is, in place of the sky, as if infinitely far away: the mesh lies around the camera wherever that goes, so of its place only rotation and scale count, and the scale is not seen. For painted mountains and horizons. It is always drawn as Material.unlit, from both sides, and never cut off. The sky goes on lighting the scene and showing in mirrors, and exposure goes by the sky that is hidden; no light meets the backdrop. Its triangles are drawn in the order of the mesh, so put the farthest first; of several backdrops the largest is drawn first */
    backdrop?: boolean;
    /** Whether it casts shadows */
    cast_shadows?: boolean;
  };
  /** Metallic-roughness surface parameters */
  Material?: {
    /** Linear RGB albedo [0 to 1] */
    base_color?: Color;
    /** 0 dielectric, 1 metal [0 to 1] */
    metallic?: number;
    /** Perceptual roughness [0 to 1] */
    roughness?: number;
    /** Linear RGB [0 to 1] */
    emissive_color?: Color;
    /** Emitted luminance (cd/m2) [0 to 1e+09] */
    emissive_nits?: number;
    /** false: looks bright but lights nothing, for the glass of a lamp that has a light of its own */
    emissive_lights?: boolean;
    /** 1 is opaque [0 to 1] */
    opacity?: number;
    /** Texture asset reference; multiplies base_color. asset:tiles is built in, for ground: tiles of 1 m in the world, whatever the mesh's size, so they slide over an object that moves; reflections show their mean colour, no joints */
    base_color_texture?: string;
    /** Texture asset reference */
    normal_texture?: string;
    /** Texture asset reference, glTF channel layout */
    metallic_roughness_texture?: string;
    /** Texture asset reference; multiplies emissive_color */
    emissive_texture?: string;
    /** How opacity and the base colour texture's alpha are used: ignored; tested against alpha_cutoff; or blended, for glass and thin cloth: opacity is how much of the surface's own colour shows, its reflection stays. A window: opacity 0.1, roughness 0 */
    alpha_mode?: "opaque" | "mask" | "blend";
    /** In mask mode, alpha below this is not drawn [0 to 1e+06] */
    alpha_cutoff?: number;
    /** Draw and light back faces */
    double_sided?: boolean;
    /** The picture shows base_color, times vertex colours and base_color_texture, as exactly that colour, day and night: no light, fog, exposure or tone curve changes it, only the camera's vignette. 1 is the screen's white at any exposure and nothing is brighter; a glow is for the mesh to draw, as with the alpha of its vertices. It does not bloom, and the exposure takes no notice of it. For maps, markers, signs and drawn backgrounds. alpha_mode, opacity and the alpha of vertices work as ever. Other surfaces meet it as matt, of its base_color: it casts shadows and reflects light, but gives none; MeshRenderer.light_visible false ends that too. Roughness, metallic, emissive, the normal texture, clear_depth and layers have no effect */
    unlit?: boolean;
    /** Above 0 the surface is like water: it mirrors, and what lies below shows through, tinted by how much water is in between. The value is how far one sees into it, until 2 % of the contrast is left: 0.5 in a murky pond, 5 in a lake, 30 in a clear sea. base_color is then the colour that deep water takes on; roughness, metallic, opacity and textures have no effect. Lay a flat mesh of its own over the ground below (m) [0 to 10000] */
    clear_depth?: number;
    /** With clear_depth: height of the waves, about 25 times as long as they are high: 0.01 in a basin, 0.05 on a pond, 0.3 on a lake. They move while the simulation runs (m) [0 to 100] */
    wave_height?: number;
    /** Only acts on water, that is with clear_depth above 0; on any other surface it does nothing. How densely foam covers the water at the shore and around what stands in it, as far as it is less deep than five times wave_height. 0 is none, 0.3 a soft rim, 1 is white [0 to 1] */
    foam?: number;
    /** Ground of up to 8 kinds in one material, painted pixel by pixel with ragged borders, fine grain, rock bands and bumps: [{kind: grass|earth|rock|sand|snow}] is enough and looks right. Each may also set base_color and second_color (linear [r,g,b]; broad soft patches run between them), roughness, scale (metres across a patch), grain, strata, bump, patches (0 to 1), emissive_color, emissive_nits. How much of which a place is comes from the mesh's vertices: mesh.set layer_weights, one number per layer and vertex; without them it is all of the first layer. The pattern lies in the mesh's own coordinates, so it moves with the mesh, and pieces of one ground must share them: pieces placed by their transforms show seams. Vertex colours multiply. base_color, textures, metallic and opacity of the material are not used with layers. patches lays lighter and darker, warmer and cooler areas a few metres across over a layer, and small tufts where it has no bands, so that it looks less uniform and keeps its colour on average; grass and rock bring 0.8, the other kinds and a layer with only a base_color 0 */
    layers?: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** With layers: how ragged their borders are, 0 straight along the weights [0 to 1] */
    border?: number;
    /** Only acts on water, that is with clear_depth above 0. How fast it flows. Level water runs towards rising V of the mesh's texture coordinates, which so lead a river round its bends, and takes waves and foam along. Where the mesh is steeper than 45 degrees water falls, however V runs, as a sheet of white streaks. There this is the speed at the upper edge only: below it gravity makes it faster, by itself. foam then says how white it is at its foot; any water that it falls into foams and ripples there. U has to run from 0 to 1 across a sheet that falls. 0 is still, 0.3 a slow river, 1.5 a brook. Where V is the same all over a mesh, level water stays still, and the scene's issues say so (m/s) [-100 to 100] */
    flow?: number;
  };
  /** Sun-like light along -Z */
  DirectionalLight?: {
    /** Linear RGB. Leave it white for the sun: a computed sky takes it as the colour above the air, which already reddens sunlight, and a tint colours the sky as well [0 to 1] */
    color?: Color;
    /** Illuminance on a facing surface; the sun has about 100000. Where the sky is computed (no SkyLight.nits), the strongest light is its sun, and lux is what it delivers to the ground from overhead, 82 % of what it has above the air: lower down the air dims and reddens it, to nothing as it sets (lx) [0 to 1e+07] */
    lux?: number;
    /** Apparent size, for soft shadows (rad) [0 to 3.1415927] */
    angular_diameter?: Angle;
    /** Whether it casts shadows */
    cast_shadows?: boolean;
    /** How much of this light drifting clouds take where they are; 0: no cloud shadows. They cover the share of the ground that SkyLight.cloud_cover says (0.16 without a SkyLight), so the ground gets on average 1 - cloud_shadow_strength * cloud_cover of the light. Skylight and the sun's disk stay as they are [0 to 1] */
    cloud_shadow_strength?: number;
    /** The width of a patch of cloud shadow; 20 suits a board of 20 to 50 m. They drift with the sky's wind, a width in 84 s, and repeat every ten widths (m) [1 to 10000] */
    cloud_shadow_size?: number;
  };
  /** Light emitting in all directions */
  PointLight?: {
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** Luminous flux (lm) [0 to 1e+09] */
    lumens?: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range?: number;
    /** Radius of the emitter, for soft shadows (m) [0 to 1000] */
    source_radius?: number;
    /** Whether it casts shadows */
    cast_shadows?: boolean;
    /** A picture that the lamp throws, such as a lantern's cut-outs: its RGB times color says what gets through, and lumens count without it. It lies round the lamp as a map of the world: the middle looks along -Z, the top row up (+Y), and it turns with the entity. RectLight and DirectionalLight have no pattern. 1024x512 is plenty */
    pattern?: string;
  };
  /** Cone of light along -Z */
  SpotLight?: {
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** Flux emitted by the cone: peak candela = lumens / (2 pi (1 - (cos inner_angle + cos outer_angle) / 2)) (lm) [0 to 1e+09] */
    lumens?: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range?: number;
    /** Radius of the emitter, for soft shadows (m) [0 to 1000] */
    source_radius?: number;
    /** Full-intensity half-angle (rad) [0 to 1.55] */
    inner_angle?: Angle;
    /** Cutoff half-angle (rad) [0.001 to 1.55] */
    outer_angle?: Angle;
    /** Whether it casts shadows */
    cast_shadows?: boolean;
    /** A picture that the lamp throws, such as a window's bars: its RGB times color says what gets through, and lumens count without it. It fills the square round the cone, as seen from the lamp: right is +X, up +Y, and it turns with the entity. RectLight and DirectionalLight have no pattern. 512x512 is plenty for a window */
    pattern?: string;
  };
  /** Rectangular area light */
  RectLight?: {
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** Surface luminance (cd/m2) [0 to 1e+09] */
    nits?: number;
    /** Size along local X (m) [0.001 to 10000] */
    width?: number;
    /** Size along local Y (m) [0.001 to 10000] */
    height?: number;
    /** Distance at which the light ends (m) [0.01 to 1e+06] */
    range?: number;
    /** Emit from both faces */
    two_sided?: boolean;
    /** Whether it casts shadows */
    cast_shadows?: boolean;
  };
  /** Light from the surrounding environment. A computed sky has a light blue haze near the ground by default, from 15 m from the camera on and whole from 75 m: far things fade in it, and it lies where the scene has no ground. A HeightFog replaces it; one with density 0 removes it */
  SkyLight?: {
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** Factor on the light of the sky, computed or uniform; 0 turns it off [0 to 1e+06] */
    intensity?: number;
    /** 0: the computed sky that the strongest DirectionalLight makes, which is there without a SkyLight too. More: a uniform sky of this luminance in its place (cd/m2) [0 to 1e+09] */
    nits?: number;
    /** Environment map asset reference */
    environment?: string;
    /** Rotation about +Y (rad) [-6.2831855 to 6.2831855] */
    yaw?: Angle;
    /** How clear the air of the computed sky is: the distance at which 2 % of the contrast is left near the ground. 20000 in haze, 54000 on a slightly hazy day, 215000, the default, in very clear air, 285000 and more without any haze. Less makes the sky whiter, shadows brighter and a low sun weaker; for fog near the ground add a HeightFog (m) [5000 to 3e+05] */
    visual_range?: number;
    /** The share of the computed sky that clouds cover: 0 none, 0.16, the default, scattered heaps, 0.5 half of it, 1 all. They drift with the simulation, light the scene as a part of the sky and are seen in reflections; for their shadows on the ground see DirectionalLight.cloud_shadow_strength [0 to 1] */
    cloud_cover?: number;
    /** How much of the light of the visible computed sky falls on matte surfaces, so how bright shadows are by day. 1, the default, is what the visible sky really gives; less makes shadows deeper than that. Mirrors, water and gloss always show the sky as the eye sees it. A uniform sky (nits) always gives all of its light [0 to 4] */
    diffuse?: number;
  };
  /** Fog or haze over the whole scene, densest at the height of its entity and below. The sun and the sky light it; lamps do not yet, and nothing casts shadows into it. It replaces the light blue haze near the ground that a computed sky has by default, from 15 m from the camera on; density 0 removes that haze and adds nothing */
  HeightFog?: {
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** Distance at which 2 % of the contrast is left, at the height of the entity: 20000 on a clear day, 5000 in haze, below 1000 in fog (m) [1 to 1e+06] */
    visual_range?: number;
    /** Height above the entity over which the density falls to 37 % (m) [1 to 1e+06] */
    falloff?: number;
    /** What is nearer to the camera stays clear, so that rooms do; 0 for thick fog (m) [0 to 1e+06] */
    start?: number;
    /** Factor on the density that visual_range gives. 0: no fog, and none of the haze that a computed sky has by default; the clear air of the sky before distant things stays, see aerial_perspective [0 to 1000] */
    density?: number;
  };
  /** Haze in a room or mist over water: fills a box or a ball as large as the entity's scale. The sun, lamps with their shadows, and in radiance mode the light around light it. Reflections and bounced light do not have it. At most 32 are drawn at once */
  FogVolume?: {
    /** sphere: the ball that fits into the box */
    shape?: "box" | "sphere";
    /** Linear RGB [0 to 1] */
    color?: Color;
    /** How far one sees in it, until 2 % of the contrast is left: 40 is light haze in a hall, 10 heavy, 2 the spray of a waterfall (m) [0.05 to 1e+06] */
    visual_range?: number;
    /** How much of the way from its surface to its middle it takes to reach its density. 0: a sharp edge [0 to 1] */
    softness?: number;
    /** 0: even, 1: torn into puffs. It is as dense as without on average [0 to 1] */
    noise?: number;
    /** Size of the largest puffs (m) [0.01 to 10000] */
    noise_size?: number;
    /** How the puffs drift, in the world, while the simulation runs. The volume stays (m/s) [-1000 to 1000] */
    wind?: Vec3;
  };
  /** Many small things that come out of the entity while the simulation runs: embers over a torch, drops, dust, leaves. They go with the entity, its scale does not change them, and without a simulation they stand still as if they had always run. They light nothing, cast no shadow, and mirrors do not show them. A scene has at most 16384 at once, counted as rate times lifetime */
  Particles?: {
    /** How many are born per second. Another rate deals all of them anew (1/s) [0 to 20000] */
    rate?: number;
    /** Each lives 0.7 to 1.3 times this (s) [0.01 to 600] */
    lifetime?: number;
    /** Size of the box around the entity in which they start (m) [0 to 10000] */
    area?: Vec3;
    /** With which they start, in the entity's space (m/s) [-1000 to 1000] */
    velocity?: Vec3;
    /** The most that one starts off that way: {"deg":20}; {"deg":180} is all around (rad) [0 to 3.1415927] */
    spread?: Angle;
    /** 1 falls as everything does, below 0 rises [-10 to 10] */
    gravity?: number;
    /** How fast they flutter to and fro (m/s) [0 to 100] */
    turbulence?: number;
    /** Across, at birth. Each shrinks to 0 over its life (m) [1e-04 to 100] */
    size?: number;
    /** Linear RGB of its light, or of its surface with emissive_nits 0 [0 to 1] */
    color?: Color;
    /** How bright they glow. 0: they are matt, and lamps, sun and the light around them light them (cd/m2) [0 to 1e+09] */
    emissive_nits?: number;
    /** Each is drawn as long as the way it goes in this time, and as much fainter, as on a photograph exposed that long (s) [0 to 1] */
    stretch?: number;
  };
  /** Makes the entity solid, or with sensor a region that reports what is in it. Sizes are multiplied by the entity's scale, so the defaults fit the built-in meshes */
  Collider?: {
    /** mesh: the triangles of an asset; a dynamic body takes their convex hull */
    shape?: "box" | "sphere" | "capsule" | "mesh";
    /** box: full extent (m) [0 to 1e+05] */
    size?: Vec3;
    /** sphere and capsule (m) [0.01 to 10000] */
    radius?: number;
    /** capsule: from end to end, along Y (m) [0.01 to 10000] */
    height?: number;
    /** Of the shape from the entity (m) [-1e+05 to 1e+05] */
    offset?: Vec3;
    /** 0 slides like ice [0 to 2] */
    friction?: number;
    /** How much it bounces [0 to 1] */
    restitution?: number;
    /** Nothing bumps into it */
    sensor?: boolean;
    /** shape mesh: the mesh; empty: the MeshRenderer's */
    mesh?: string;
    /** Physics layer; empty: default */
    layer?: string;
    /** Names of the layers it meets, separated by spaces; empty: all. Two meet if each mask has the other's layer */
    mask?: string;
  };
  /** Lets an entity with a Collider move: fall and be pushed, or with kinematic follow its Transform and push */
  RigidBody?: {
    /** Weight (kg) [0.001 to 1e+06] */
    mass?: number;
    /** Moved only by its Transform: a door, a lift */
    kinematic?: boolean;
    /** 1 falls as everything does [-10 to 10] */
    gravity_scale?: number;
    /** Slows movement [0 to 1] */
    linear_damping?: number;
    /** Slows turning [0 to 1] */
    angular_damping?: number;
    /** Looks along its way, so that a fast small thing does not pass through walls */
    continuous?: boolean;
  };
  /** An upright capsule that walks and jumps, centred on the entity; sim.move says where to. The entity's scale does not change it */
  CharacterController?: {
    /** Of the capsule (m) [0.05 to 10] */
    radius?: number;
    /** From end to end (m) [0.1 to 20] */
    height?: number;
    /** At most (m/s) [0 to 100] */
    speed?: number;
    /** Upwards at the start of a jump (m/s) [0 to 100] */
    jump_speed?: number;
    /** What it climbs without jumping (m) [0 to 2] */
    step_height?: number;
    /** Steepest ground it stands on (rad) [0 to 1.5] */
    max_slope?: Angle;
    /** Against dynamic bodies (N) [0 to 1e+05] */
    push_force?: number;
    /** Physics layer; empty: default */
    layer?: string;
    /** Layers it meets; empty: all */
    mask?: string;
  };
  /** Plays the clips of an imported model on the skinned meshes and Sockets below the entity while the simulation runs. Set clip to change over smoothly; the engine never writes this component */
  Animator?: {
    /** models/knight.glb#animation/Idle, also from another file whose joints have the same names; empty: the pose in the file */
    clip?: string;
    /** 1 as authored, 0 stands still, below 0 backwards [-100 to 100] */
    speed?: number;
    /** false: it plays once and stays at the end */
    loop?: boolean;
    /** Where in the clip it starts, and what is shown without a simulation. Setting it anew jumps there (s) [0 to 1e+05] */
    time?: number;
    /** How long going over from the clip before takes (s) [0 to 60] */
    blend_time?: number;
    /** Another number than before plays the clip again from time, within blend_time. The number itself means nothing. animator.play counts it [0 to 1e+06] */
    restart?: number;
    /** [{clip, time, name}]: the script of this entity hears on_message(name) each time the clip it names passes that second */
    events?: { clip: string; time: number; name: string }[];
    /** Up to 4 slots over the clip, in order: [{clip, from, weight, speed, loop, time, blend_in, blend_out, restart, additive, reference: {clip, time}}]. from: a joint; it and all below are moved. {} is an empty slot. animator.play with layer writes it */
    layers?: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
  };
  /** Goes with a joint of the nearest Animator above, which sets this entity's Transform. Put what a figure holds or wears below it */
  Socket?: {
    /** Name of the joint, such as handslot.r */
    joint?: string;
  };
  /** Plays a sound while the simulation runs, from where the entity is */
  AudioSource?: {
    /** Project path of a wav, mp3, flac or ogg file, or built in: asset:step, hit, door, coin, click, whoosh, explosion, fire */
    clip?: string;
    /** 1: as in the file [0 to 4] */
    volume?: number;
    /** Also the speed [0.25 to 4] */
    pitch?: number;
    /** Over and over, without a gap */
    loop?: boolean;
    /** Starts when the run first sees it */
    autoplay?: boolean;
    /** Heard from its place; false: the same everywhere, as music */
    spatial?: boolean;
    /** Full volume up to here, then it falls by the inverse law (m) [0.01 to 1e+05] */
    min_distance?: number;
    /** Silent from here on; it fades over the last fifth (m) [0.01 to 1e+05] */
    max_distance?: number;
    /** Another number than before plays the clip again from its start. The number itself means nothing [0 to 1e+06] */
    restart?: number;
  };
  /** The sounds are heard from here; without one, from the camera. Of several, the one with the lowest ID */
  AudioListener?: {
  };
  /** Game logic: a TypeScript file of the project, run while the simulation runs */
  Script?: {
    /** Path within the project, e.g. scripts/door.ts */
    file?: string;
    /** Values for the parameters the script declares; those left out keep their defaults */
    params?: Record<string, number | boolean | string | Vec3>;
  };
  /** Voxel ground with caves and overhangs, made from a list of strokes; terrain.add appends to it */
  Terrain?: {
    /** Lowest corner of its bounds, from the entity's position (m) */
    min?: Vec3;
    /** Highest corner (m) */
    max?: Vec3;
    /** Distance between samples; 0.5 shows things of 1 m and more (m) [0.25 to 2] */
    cell?: number;
    /** Another number: other noise on rough strokes and other mottling [0 to 1e+06] */
    seed?: number;
    /** [{name, color: [r,g,b], color2?, roughness?, emissive?, kind?, scale?, grain?, strata?, bump?, patches?}], at most 16. kind (grass, earth, rock, sand or snow) paints it pixel by pixel as Material.layers does, and brings colours of its own; so do scale, grain, strata, bump and patches */
    materials?: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** [{op: add|subtract|smooth|paint|flatten|erase, shape: {kind: ground|box|sphere|path|hill|prism|trench, ...}, material?, blend?, rough?, seed?, strength?, tag?}], applied in order */
    strokes?: { clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[];
    /** false: it is only seen */
    collide?: boolean;
    /** Collision layer */
    layer?: string;
  };
}
type ComponentName = keyof Components;

/** One operation of scene.apply. */
type Operation =
  | ({ op: "create" } & { path?: string; parent?: string; set?: ComponentsInput; as?: string; })
  | ({ op: "set" } & { entity: string; set: ComponentsInput; })
  | ({ op: "patch" } & { entity: string; patch: ComponentsInput; })
  | ({ op: "remove" } & { entity: string; components: ComponentName[]; })
  | ({ op: "destroy" } & { entity: string; })
  | ({ op: "reparent" } & { entity: string; parent: any; keep?: "local" | "world"; })
  | ({ op: "duplicate" } & { entity: string; parent?: string; name?: string; set?: ComponentsInput; as?: string; })
  | ({ op: "scatter" } & { source?: string; set?: ComponentsInput; count: number; area: { center: Vec3; radius?: number; size?: number[]; }; seed?: number; parent?: string; name?: string; random_yaw?: boolean; scale_range?: number[]; });

interface Commands {
  /** Find entities; all filters must match. Ordered by ID and paged. */
  "scene.query": { args: { ids?: string[]; with?: ComponentName[]; name?: string; path_prefix?: string; region?: { center?: Vec3; radius?: number; min?: Vec3; max?: Vec3; }; where?: ({ field: string; op: "eq" | "ne" | "lt" | "le" | "gt" | "ge" | "contains"; value: any; })[]; fields?: string[]; limit?: number; after?: string; count_only?: boolean; world?: "authored" | "running"; }; result: { total: number; entities: (Record<string, any>)[]; next_after: string; } };
  /** Run a list of operations as one atomic change. Each is {"op": name, ...}:   create {path?, parent?, set?, as?}: Create an entity. A Transform is always added.   set {entity, set}: Add or replace whole components; fields you omit return to their defaults.   patch {entity, patch}: Change only the given fields of components, adding missing components.   remove {entity, components}: Remove components.   destroy {entity}: Destroy an entity and its descendants.   reparent {entity, parent, keep?}: Move an entity under another parent.   duplicate {entity, parent?, name?, set?, as?}: Copy an entity and its descendants.   scatter {source?, set?, count, area, seed?, parent?, name?, random_yaw?, scale_range?}: Place many copies at seeded random positions. Give source or set. */
  "scene.apply": { args: { ops: Operation[] } & { label?: string; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Create an entity. A Transform is always added. */
  "entity.create": { args: { path?: string; parent?: string; set?: ComponentsInput; as?: string; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Add or replace whole components; fields you omit return to their defaults. */
  "entity.set": { args: { entity: string; set: ComponentsInput; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Change only the given fields of components, adding missing components. */
  "entity.patch": { args: { entity: string; patch: ComponentsInput; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Remove components. */
  "entity.remove": { args: { entity: string; components: ComponentName[]; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Destroy an entity and its descendants. */
  "entity.destroy": { args: { entity: string; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Move an entity under another parent. */
  "entity.reparent": { args: { entity: string; parent: any; keep?: "local" | "world"; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** Copy an entity and its descendants. */
  "entity.duplicate": { args: { entity: string; parent?: string; name?: string; set?: ComponentsInput; as?: string; }; result: { created: string[]; created_total: number; changed: number; destroyed: number; aliases: Record<string, any>; entry: number; } };
  /** The first solid thing along a ray in the running world. Sensors are passed through. */
  "sim.raycast": { args: { origin: Vec3; direction: Vec3; max_distance?: number; ignore?: string; layers?: string; }; result: { hit: boolean; entity?: string; entity_path?: string; point?: Vec3; normal?: Vec3; distance?: number; } };
  /** What is touching (closer than 2 cm) in the running world: pairs in which one can move. a is the sensor or the mover; the normal points from b to a. */
  "sim.contacts": { args: { entity?: string; }; result: { contacts: ({ a: string; a_path: string; b: string; b_path: string; point: Vec3; normal: Vec3; sensor: boolean; })[]; total: number; events_total: number; events: ({ a: string; a_path: string; b: string; b_path: string; begin: boolean; sensor: boolean; })[]; } };
  /** Push a dynamic body in the running world. */
  "sim.impulse": { args: { entity: string; impulse: Vec3; point?: Vec3; }; result: Record<string, any> };
  /** Tell a CharacterController where to walk, until told otherwise, and to jump once. The vertical part of velocity is ignored; gravity and jump_speed have it. */
  "sim.move": { args: { entity: string; velocity?: Vec3; jump?: boolean; }; result: { on_ground: boolean; } };
  /** How fast a body of the running world moves, and whether a character stands. */
  "sim.motion": { args: { entity: string; }; result: { velocity: Vec3; angular: Vec3; on_ground: boolean; } };
  /** Set the velocity of a dynamic body or a character in the running world. */
  "sim.velocity": { args: { entity: string; velocity?: Vec3; angular?: Vec3; }; result: { velocity: Vec3; angular: Vec3; on_ground: boolean; } };
  /** Put an entity somewhere in the running world, a character too; what is not given stays. A body comes to rest there. */
  "sim.place": { args: { entity: string; position?: Vec3; rotation?: Vec3; }; result: Record<string, any> };
  /** Which clips an Animator is in, in the running world, and how far. The last of playing is what its component names; those before it are being left. layers has the same for the slots of Animator.layers: a slot that never had a clip is not there, one whose clip ran once and ended says ended with weight 0, and weight is what it has of the pose just now. animator.play plays something; assets.inspect of a model lists its clips. */
  "sim.animation": { args: { entity: string; }; result: { playing: ({ clip: string; seconds: number; length: number; ended: boolean; loop: boolean; speed: number; weight: number; })[]; layers: ({ layer: number; clip: string; seconds: number; length: number; ended: boolean; loop: boolean; speed: number; weight: number; from: string; additive: boolean; })[]; } };
  /** Whether the way from one place to another is free in the running world, and if not, what blocks it: a sphere is swept, so that a slit narrower than it lets nothing through. An end given as an entity is its position, and its bodies (and what hangs under it) are not met. Sensors are passed through. */
  "sim.sees": { args: { from: any; to: any; radius?: number; eye_height?: number; ignore?: any; layers?: string; }; result: { sees: boolean; entity?: string; entity_path?: string; point?: Vec3; normal?: Vec3; distance?: number; } };
  /** The run goes back to its first tick, playing or paused as it was: the running world as authored now, the same random numbers. From a script it happens when the tick is over. The record of inputs (sim.recording) begins anew. It begins the game anew, in the first scene: to try a level again, game.load_level with the same path and value. */
  "game.restart": { args: { }; result: { state: string; tick: number; } };
  /** End the game, as the Quit button of a menu does. In an exported game the window closes and the program ends, after what the tick has begun (a game.save of the same tick is written). Under `aether run` the run stops and the engine goes on. */
  "game.quit": { args: { }; result: { state: string; tick: number; note: string; } };
  /** What the game's C++ shows to menus (game.view), asked of it at most once a tick. */
  "game.read": { args: { }; result: { value: any; } };
  /** Walk a CharacterController to a point, or after an entity, around walls, closed doors and other characters. It goes on until it is there, nav.stop, or a sim.move of the entity with a horizontal velocity (standing still does not end it). Needs a run. */
  "nav.go": { args: { entity: string; to?: Vec3; follow?: string; speed?: number; arrive?: number; turn?: number; }; result: { state: string; length: number; reaches: boolean; } };
  /** Stop one that nav.go sent, or all. */
  "nav.stop": { args: { entity?: string; }; result: { stopped: number; } };
  /** Those that nav.go sent in this run: under way, arrived, or why not and what is in the way. */
  "nav.state": { args: { entity?: string; }; result: { agents: ({ entity: string; path: string; state: string; target: Vec3; follow: { entity: string; path: string; }; remaining_m: number; reason: string; nearest: Vec3; blocked_by: ({ entity: string; path: string; })[]; })[]; total: number; } };
  /** The way on foot between two places, in the running world or else the authored one, or why there is none. */
  "nav.path": { args: { from: any; to: any; radius?: number; height?: number; step_height?: number; max_slope?: number; }; result: { found: boolean; length: number; points: Vec3[]; nearest: Vec3; reason: string; blocked_by: ({ entity: string; path: string; })[]; tiles: number; size: { radius: number; height: number; step_height: number; max_slope: number; }; } };
  /** Play a clip from its start on an entity with an Animator, also the one that it is in already. It sets Animator.clip and what else is given, and counts Animator.restart. A running simulation goes over to it from what it shows, unless a script sets that Animator there. With layer it writes that slot of Animator.layers instead, which moves a part of the body over the clip: from a joint downwards, or added to it. There an empty clip stops it. */
  "animator.play": { args: { entity: string; clip: string; layer?: number; from?: string; weight?: number; additive?: boolean; reference?: Record<string, any>; blend_out?: number; blend?: number; loop?: boolean; speed?: number; time?: number; }; result: { clip: string; } };
  /** Save the running game to <project>/saves/<slot>.save. From a script it happens when the tick is over. */
  "game.save": { args: { slot: string; }; result: { path: string; tick: number; bytes: number; not_saved: string[]; } };
  /** Put a saved game in place of the running world, starting the run if it is stopped; start() does not run again. On failure what ran goes on. From a script it happens when the tick is over, and a failure is in the log. */
  "game.load": { args: { slot: string; }; result: { tick: number; warnings: string[]; } };
  /** Stop or go on with the game: physics, navigation, animation and every script stand still, except scripts that say `always: true`. From the next tick; asked for from outside a script it is part of the recorded input. */
  "game.pause": { args: { paused: boolean; }; result: { paused: boolean; } };
  /** The saved games of the project. */
  "game.saves": { args: { }; result: { saves: (Record<string, any>)[]; } };
  /** Go on in another scene of the project: its scripts start, chance and physics begin as in a new run, the clock and the record of inputs go on. From a script it happens when the tick is over; a path that is not there is an error in the log. sim.reset and game.restart go back to the authored scene. */
  "game.load_level": { args: { path: string; carried?: any; }; result: { path: string; tick: number; } };
  /** What game.load_level brought along, and the scene the run is in. */
  "game.carried": { args: { }; result: { carried: any; level: string; } };
  /** Play a clip once (or looped) in the running world, from the next tick: at a position, following an entity, or without a place, then the same in both ears. Of the sounds played so (not those of an AudioSource) at most audio.json's max_sounds (64) are kept: the quietest goes first. */
  "audio.play": { args: { clip: string; variants?: string[]; position?: Vec3; entity?: string; keep?: boolean; volume?: number; pitch?: number; loop?: boolean; while_paused?: boolean; min_distance?: number; max_distance?: number; }; result: { voice: number; seconds: number; clip: string; } };
  /** Stop one voice, those of an entity, the kept ones, or with none of the three all. An AudioSource stays silent until its restart or clip changes. */
  "audio.stop": { args: { voice?: number; entity?: string; kept?: boolean; }; result: { stopped: number; } };
  /** How loud everything is in this run: what a volume slider sets. A run that starts again has audio.json's master_volume. */
  "audio.volume": { args: { volume: number; }; result: { master_volume: number; } };
  /** Add strokes to a Terrain: dig, build, smooth, paint, flatten or erase. The strokes are what is saved; only the pieces they touch are built again. In a run they are solid and seen a few ticks later (terrain.status). */
  "terrain.add": { args: { terrain: string; strokes: TerrainStroke[]; }; result: { first: number; count: number; entry: number; } };
  /** Take strokes off the end of a Terrain's list, from the given place on: the usual undo while sculpting. */
  "terrain.remove": { args: { terrain: string; from: number; }; result: { removed: number; entry: number; } };
  /** Ask a Terrain about many points at once, in world space, of the running world while there is one. ask: height (x, y, z each: heights, the highest floor not above the point), solid (x, y, z: solid), material (x, y, z: materials, into Terrain.materials), surfaces (x, z each: counts, and in heights every floor of the columns from the top down), ray (origin and direction: distances, normals, materials). No hit: NaN to a script, null to a tool. A script gets typed arrays and may give one as points. */
  "terrain.query": { args: { terrain: string; ask: "height" | "solid" | "material" | "surfaces" | "ray"; points: NumberList; }; result: { count: number; heights?: Float32Array; solid?: Uint8Array; materials?: Int32Array; counts?: Int32Array; distances?: Float32Array; normals?: Float32Array } };
  /** How a Terrain stands: its strokes, the changes still being built, the delay in ticks of the last one, its pieces and what building took. */
  "terrain.status": { args: { terrain: string; }; result: { strokes: number; revision: number; pending: number; delay_ticks: number; pieces: number; vertices: number; triangles: number; rebuilt_pieces: number; field_ms: number; pieces_ms: number; problem: string; } };
  /** Open a table for other players; this run is its host. The game asks for the network in network.json: {"enabled": true, "port": 47800}. What happens then arrives in on_net. */
  "net.host": { args: { name?: string; players?: number; table?: string; max_message_kb?: number; }; result: Record<string, any> };
  /** Join a host's table. The game asks for the network in network.json: {"enabled": true, "port": 47800}. What happens then arrives in on_net. */
  "net.join": { args: { address: string; code: string; name?: string; }; result: Record<string, any> };
  /** Leave the table; the host closes it for all. */
  "net.leave": { args: { }; result: Record<string, any> };
  /** Send a message, whole and in order. From a player it goes to the host, which takes 64 KiB unless net.host said more; from the host, up to 4 MiB to `to`, or to all. */
  "net.send": { args: { data?: string; bytes?: string; to?: number; }; result: { sent: boolean; } };
  /** Who is at the table. A player sees the host alone. */
  "net.peers": { args: { }; result: { role: string; me: number; peers: any[]; } };
  /** The room code of the table this run hosts, for the player to pass on; else empty. A script may ask in ui() alone. */
  "net.code": { args: { }; result: { code: string; } };
  /** Where a guest on the same network reaches the table this run hosts, as address:port; empty while it is open to this machine alone. A script may ask in ui() alone. */
  "net.addresses": { args: { }; result: { addresses: any[]; } };
  /** The host puts a player out, who is told the reason. They may join again with the code: to keep them out, net.new_code. */
  "net.drop": { args: { player: number; reason?: string; }; result: { dropped: boolean; } };
  /** The host's table gets a new room code and the old one ends. Who is at the table stays. */
  "net.new_code": { args: { }; result: Record<string, any> };
  /** Place a model in the scene as one undoable change: an entity named after the file with one child per node, carrying MeshRenderer, Camera and light components. A file that is not imported yet is imported first, and the command waits for it. The result has its bounds in the world. From a script or the game's C++ it places into the running world, also a player's file ("user:..."). */
  "assets.instantiate": { args: { asset: string; parent?: string; name?: string; position?: any; rotation?: any; scale?: any; collider?: "none" | "box" | "mesh"; wait_limit_s?: number; }; result: { entity: string; path: string; created_total: number; entry: number; bounds: Record<string, any>; } };
  /** Call a function that the game's C++ registered with game.fn; scripts have it as game.call. */
  "game.call": { args: { name: string; args?: any; }; result: { value: any; } };
  /** Free the mouse cursor, for a game that is played by pointing (input.pointer), or hold it again, which is how a run begins: a held mouse only turns (input.look). */
  "game.cursor": { args: { free: boolean; }; result: { free: boolean; } };
  /** Drag an element with drag: true as the pointer would, in the next three ticks: down on its middle, to the place, let go. The script hears drag start, move and end, and sees input.pointer (and its ray) meanwhile. A distance of 6 units or less is a click. */
  "ui.drag": { args: { name: string; by?: any; to?: any; onto?: string; entity?: string; }; result: { entity: string; tick: number; ends: number; } };
  /** Give a field the keyboard, the cursor at its end, in the next tick; without name, take it back. While a field has it the game gets no actions. */
  "ui.focus": { args: { name?: string; entity?: string; }; result: { entity: string; tick: number; } };
  /** Scroll an element with overflow "scroll" of what the scripts' ui() shows, in the next tick: by units down, or to a place. ui.tree gives its `scroll` and the height of its `content`. */
  "ui.scroll": { args: { name: string; by?: number; to?: any; entity?: string; }; result: { entity: string; tick: number; } };
  /** Type into a field of what the scripts' ui() shows, as a player would, in the next tick: text, then keys, then enter if submit. The field takes the keyboard. The script hears change and submit, and those are what sim.recording keeps. */
  "ui.type": { args: { name?: string; text?: string; keys?: string[]; submit?: boolean; entity?: string; }; result: { entity: string; tick: number; } };
  /** Ask the player for a file of their own, a model or an image; game.picked says what became of it. One at a time. */
  "game.pick": { args: { kind: "model" | "image"; }; result: { pick: number; } };
  /** What became of a pick. state: choosing, cancelled, importing, ready or failed (error says why, for the player). Once ready, asset names the file ("user:...") wherever an asset is named, in a saved game and at the next start too; of a model, meshes, materials and animations name its parts, bounds is in the file's unit (unit: "m", or "none" for STL, which has none), and notes says, a sentence each, what was left out or made smaller. */
  "game.picked": { args: { pick: number; }; result: { state: string; name: string; error: string; asset: string; bytes: number; triangles: number; bounds: any; unit: string; meshes: string[]; materials: string[]; animations: string[]; notes: string[]; } };
  /** The files that are kept from earlier picks, with what game.picked said of each. */
  "game.assets": { args: { }; result: { assets: (Record<string, any>)[]; bytes: number; most_bytes: number; most_files: number; } };
  /** Remove a kept file. What still names it shows nothing, as with any missing asset. */
  "game.forget": { args: { asset: string; }; result: { removed: boolean; } };
  /** Run a script by somebody else than the game's makers (a player, an AI) on an entity of the running game: JavaScript, `export default script({state, start, update, on_message, ui, on_ui})`. It sees and moves that entity and what is below it, and can send to the game (game.send, on_author there); nothing else. Another one replaces it. Each author has a heap of 8 MB and a budget a tick after the game's own scripts. */
  "author.load": { args: { author: string; name?: string; entity: string; source: string; }; result: Record<string, any> };
  /** A file that this author's scripts may import (import {x} from './name.js'), for those loaded after it. */
  "author.file": { args: { author: string; name: string; source: string; }; result: Record<string, any> };
  /** Take an author's script off an entity, with its state and its screen; without `entity` all of the author's scripts and files. */
  "author.unload": { args: { author: string; entity?: string; }; result: Record<string, any> };
  /** A message to on_message(name, data) of an author's script. At most 50 reach an author's scripts in a tick; the rest wait. */
  "author.send": { args: { author: string; entity: string; name: string; data?: any; }; result: Record<string, any> };
  /** Where in the picture ui() of an author's scripts may show, under the author's name. Without an area it shows nothing. */
  "author.area": { args: { author: string; area?: any; }; result: Record<string, any> };
  /** How an author's scripts are doing: off and why, errors, and for tools and menus ms of processor time a tick and memory_mb. Those two differ from computer to computer: show them, decide nothing by them. */
  "author.status": { args: { author?: string; }; result: { authors: any[]; } };
  /** Make or replace a mesh while the game runs, for MeshRenderer.mesh and mesh colliders: "runtime:<name>". Pictures, light and collisions take the new triangles at once, and the old ones are let go. Make what changes often, such as terrain, in pieces: only the piece that is set is built again. The mesh belongs to the run: sim.reset, game.restart, game.load and a change of level drop it (mesh.list). After game.load colliders still have the triangles they had when the game was saved, until the mesh is made again or removed. */
  "mesh.set": { args: { name: string; positions: NumberList; indices: NumberList; normals?: NumberList; uvs?: NumberList; colors?: NumberList; layer_weights?: NumberList; groups?: ({ count: number; material?: string; })[]; }; result: { mesh: string; vertices: number; triangles: number; } };
  /** Drop a mesh that mesh.set made. What still names it is not drawn and collides with nothing. */
  "mesh.remove": { args: { name: string; }; result: { removed: boolean; } };
  /** The meshes that mesh.set made in this run. */
  "mesh.list": { args: { }; result: { meshes: (Record<string, any>)[]; } };
  /** The documents of the game: its own files, kept beside its saved games. */
  "document.list": { args: { folder?: string; removed?: boolean; }; result: { documents: (Record<string, any>)[]; } };
  /** The text of a document, or with previous the version before its last change. What a script reads is not in sim.recording: a run that depends on it repeats only with the same documents. */
  "document.read": { args: { name: string; previous?: boolean; }; result: { content: string; bytes: number; when: string; } };
  /** Remove a document. Its last text is kept as the version before: document.read with previous gives it, to write it again, and document.list with removed names it. Removed ones count against the limits, and the oldest go first. */
  "document.remove": { args: { name: string; }; result: { name: string; previous: boolean; } };
  /** Write a document: all of it or nothing, and the version it replaces is kept (document.read with previous). Text of at most 4 MB; for data, JSON.stringify it. */
  "document.write": { args: { name: string; content: string; }; result: { name: string; bytes: number; previous: boolean; } };
}

// The actions of input.json.
type ActionName = "attack" | "interact" | "jump" | "look" | "menu" | "move" | "run";
type AxisName = "look" | "move";
interface Input {
  /** [x right, y forward], no longer than 1. */
  readonly move: [number, number];
  /** [right, up]: how far to turn in this tick, in degrees. */
  readonly look: [number, number];
  axis(name: AxisName): [number, number];
  held(name: ActionName): boolean;
  /** True in the one tick in which it went down. */
  pressed(name: ActionName): boolean;
  released(name: ActionName): boolean;
  /** The mouse, for a game that is played by pointing: null unless game.cursor has freed it (sim.input gives it without a window). */
  readonly pointer: Pointer | null;
}

type PointerButton = "left" | "right" | "middle";

interface Pointer {
  /** In the picture: 0,0 its top left corner, 1,1 its bottom right one. */
  readonly x: number;
  readonly y: number;
  /** Width over height of the picture. */
  readonly aspect: number;
  /** Pixels of the display from the picture's top to its bottom: a drag of 4 pixels is 4 / height. */
  readonly height: number;
  /** Notches of the wheel in this tick; positive away from the user. */
  readonly wheel: number;
  /** A screen of ui() has it: it is over something to press, or a menu is open, or a button went down there. A script
      without `always` sees no such button, and no wheel over a screen. */
  readonly over_ui: boolean;
  held(button?: PointerButton): boolean;
  pressed(button?: PointerButton): boolean;
  released(button?: PointerButton): boolean;
  /** From the camera through the pointer, for sim.raycast: aether.call("sim.raycast", { ...pointer.ray!, max_distance: 100 }).
      Null if the scene has no camera. As the camera was when the script asks. */
  readonly ray: { readonly origin: [number, number, number]; readonly direction: [number, number, number] } | null;
}

/** An entity of the running scene. Reading and writing a component's field through it acts on the scene at once. */
declare class Entity {
  private constructor();
  readonly id: EntityId;
  readonly path: string;
  /** False once it has been destroyed. */
  readonly exists: boolean;
  has(name: ComponentName): boolean;
  get<K extends ComponentName>(name: K): Components[K] | undefined;
  /** Relative to the parent. */
  readonly transform: Components["Transform"];
  /** For an entity with an Animator: plays the clip from its start, going over from what is shown. */
  readonly animator: { play(clip: string, options?: { blend?: number; loop?: boolean; speed?: number; time?: number; layer?: number; from?: string; weight?: number;
    additive?: boolean; reference?: { clip: string; time?: number }; blend_out?: number }): void };
  /** A sound at this entity, from the next tick; no AudioSource needed. With variants, one of clip and them is taken by
      the script's random numbers. Returns the voice, for audio.stop. */
  play(clip: string, options?: { volume?: number; pitch?: number; loop?: boolean; while_paused?: boolean; variants?: string[]; min_distance?: number; max_distance?: number }): number;
  /** The clips it is in, the last being the one its Animator names. */
  /** Without a layer: the Animator's own clips. */
  animation(layer?: number): Commands["sim.animation"]["result"]["playing"];
  /** A message for on_message of this entity's script, delivered in this tick after all updates. False if it is gone. */
  send(name: string, data?: Data): boolean;
}

/** What a message carries: a copy of it, as JSON, up to 4 KB. An entity in it arrives as its ID, which find() takes. */
type Data = null | boolean | number | string | Entity | readonly Data[] | { readonly [key: string]: Data | undefined };

declare const game: {
  /** Goes on in another scene of the project when this tick is over: its scripts start anew. `carried` (JSON, up to 64 KB)
      is read there as game.carried. */
  load_level(path: string, carried?: unknown): void;
  /** What load_level brought to this scene; null in the first. */
  readonly carried: any;
  /** A function that the project's C++ (game/) registered with game.fn: what it returns. */
  call(name: string, args?: unknown): any;
  /** What the C++ shows to menus (game.view); null if nothing. */
  read(): any;
};

/** What happened at the network table. A host: hosting, join, back, message, leave, failed. A player: joined (peer:
    one's own number, name: the host's), message, lost, failed. The host is peer 1. "error": this script's on_net or
    on_message failed on what player `peer` sent; reason says how.

    Who a player is: at a host, "join" and "back" bring `who`, 32 characters that stand for the player's key at this
    table. It is the same every evening and cannot be claimed by anybody without that key: keep seats, roles and private
    notes under `who`. `name` is what they call themselves and PROVES NOTHING: never give anything to a name. A player's
    second computer, or one set up anew, has another `who`: let the host say "this is Ann" and keep both. "back": the same
    key came again while its old connection was still held; the newer one has the seat, under the same `peer`, and there
    is no "leave" or "join". */
interface NetEvent {
  type: "hosting" | "joined" | "join" | "back" | "leave" | "message" | "lost" | "failed" | "error";
  /** Of join and back, at the host: see above. */
  who?: string;
  /** Of hosting: the table's id. Keep it with the campaign (in state that is saved) and give it to host() next time. */
  table?: string;
  peer?: number;
  name?: string;
  /** Of a message: its text, or its bytes. */
  data?: string | ArrayBuffer;
  reason?: string;
}

/** Network play: one host, its players, who talk to the host alone. network.json: {"enabled": true}. A message arrives
    whole and in order, or the connection ends. A name proves nothing about who sent it.
    For the home network, not for the internet yet.
    A host hears each player at a measured pace: about ten short messages a tick, fewer when they are long or what the
    script does with them is slow. What waits is heard later. */
declare const net: {
  /** max_message_kb: most of one message of a player, default 64; a longer one puts the player out. */
  /** `table`: the id that an earlier "hosting" event brought; without it every player is somebody new. */
  host(options?: { name?: string; players?: number; max_message_kb?: number; table?: string }): void;
  /** `code`: what the host's player passes on. */
  join(address: string, options: { code: string; name?: string }): void;
  /** The room code of the table this run hosts, to show: only in ui(), so that it gets into no save and no record. */
  code(): string;
  /** Where guests on the same network reach the table this run hosts ("address:port"), to show; empty: this machine
      alone. A table is open to others only with "lan": true in network.json, under aether run only with --lan. */
  addresses(): string[];
  leave(): void;
  /** The host puts a player out, who is told the reason. To keep them out: newCode(). */
  drop(player: number, reason?: string): boolean;
  /** A new room code for the host's table; the old one ends, and who is at the table stays. */
  newCode(): void;
  /** To the host, or from the host to one player or all. False when there is nobody by that number. */
  send(data: string | ArrayBuffer | ArrayBufferView, to?: number): boolean;
  peers(): { role: "" | "host" | "player"; me: number; peers: { id: number; name: string }[] };
};

/** What a script by somebody else than the game's makers sent with game.send(name, data). It is that person's word: check
    `name` and all of `data` before you do anything by it. `author` is who, as you gave it to authors.load. */
interface AuthorMessage { readonly author: string; readonly name: string; readonly from: Entity; readonly data: any }
/** Scripts by others: a player's, or what an AI writes while people play. JavaScript, never TypeScript. You say who an
    author is: one heap of 8 MB, one budget a tick after the game's own scripts. Such a script sees and moves its
    entity and what is below it, and can send to on_author here; it has no aether, net, scene or input. They run on the
    host only. Switching one off is the host's: author.off, from the game's C++ or a tool. Only for people who know each
    other and an AI that the host started: before strangers can share scripts, these need a process of their own (the engine's
    docs/scripting/authors.md, "What this does not protect from"). */
declare const authors: {
  /** Onto an entity; another one replaces it. Throws with the reason if it cannot run; what was there then goes on.
      `author`, here and below: who it is. Of a player that is `who` of on_net, never the name they give, which proves
      nothing; of an AI any word of your own. `name` is what is shown for them, behind the beginning of `author`. */
  load(author: string, entity: Entity | string, javascript: string, name?: string): void;
  /** A file that this author's scripts may import as "./name.js", for those loaded after it. */
  file(author: string, name: string, javascript: string): void;
  /** The script with its state and its screen; without an entity all of this author's, the files too. */
  unload(author: string, entity?: Entity | string): void;
  /** To on_message(name, data) of an author's script. */
  send(author: string, entity: Entity | string, name: string, data?: Data): void;
  /** Where its ui() may show, [x, y, width, height] of the picture, each 0 to 1; the author's name is above it. None: nowhere. */
  area(author: string, area?: [number, number, number, number]): void;
  /** `ms` (a tick) and `memory_mb` are there in ui() only: they differ from computer to computer. */
  status(author: string): { author: string; off: boolean; why?: string; errors: number; ms?: number; memory_mb?: number; scripts: { entity: EntityId; entity_path?: string; running: boolean; error?: string; resting?: string }[] };
};

declare const scene: {
  /** A message for every script that has on_message, the sender's too. */
  send(name: string, data?: Data): void;
};

interface EntityRef { readonly __entity: string }
interface Range { readonly __range: Vec3 }
/** A parameter that names an entity, by path or ID. */
declare function entityRef(path: string): EntityRef;
/** A number parameter with limits. */
declare function range(value: number, min: number, max: number): Range;
/** The entity at a path ("/house/door") or with an ID. Throws if there is none. */
declare function find(path: string): Entity;
declare function tryFind(path: string): Entity | undefined;

type NumberList = number[] | Float32Array | Float64Array | Uint32Array | Uint16Array | Uint8Array | Int32Array | Int16Array | Int8Array;
type TerrainMaterial = { name: string; color: Vec3; color2?: Vec3; roughness?: number; emissive?: Vec3 };
type TerrainShape =
  | { kind: "ground"; from: [number, number]; to: [number, number]; height: number; relief?: number; scale?: number }
  | { kind: "box"; min: Vec3; max: Vec3; round?: number }
  | { kind: "sphere"; center: Vec3; radius: number }
  | { kind: "path"; points: Vec3[]; radius: number | number[]; flat?: boolean }
  | { kind: "hill"; center: Vec3; radius: number; height: number; plateau?: number }
  | { kind: "prism"; points: [number, number][]; bottom: number; top: number; batter?: number; round?: number; wobble?: number }
  | { kind: "trench"; points: Vec3[]; width: number; flare?: number; height?: number };
type TerrainStroke = { op: "add" | "subtract" | "smooth" | "paint" | "flatten" | "erase"; shape: TerrainShape; material?: string; blend?: number; rough?: number; seed?: number; strength?: number; tag?: string };
type ParamValue<T> = T extends EntityRef ? Entity : T extends Range ? number : T extends boolean ? boolean : T extends number ? number : T extends string ? string : T extends number[] ? Vec3 : never;

interface ScriptSelf<P, S> {
  /** The entity the script is on. */
  readonly entity: Entity;
  /** What the player does in this tick. */
  readonly input: Input;
  readonly params: { readonly [K in keyof P]: ParamValue<P[K]> };
  state: S;
}
interface ScriptDefinition<P, S> {
  /** What a scene can set per entity: a default each, as number, range(), boolean, string, [x, y, z] or entityRef(). */
  params?: P;
  /** Kept when the file is changed while the game runs. */
  state?: S;
  /** Once, before the first update. */
  start?(): void;
  /** Every tick, 60 times a second; dt is in seconds. */
  update?(dt: number): void;
  /** Text and menus, after the updates of every tick. It only reads: the game is closed to it, and it is not to change this.state. */
  ui?(): UIElement | null | undefined | false;
  /** Goes on while the game is paused (game.pause): a menu, and whatever else must. */
  always?: boolean;
  /** MB of memory for this file, 16 if not said, at most 256; the files that ask for more than 16 share 768. What the
      top level of a file makes is under 16 whatever is asked for: make large things in start(). */
  memory_mb?: number;
  /** What the player did with a button, slider or toggle of this script's ui(), by keyboard, gamepad or mouse, or "back" (Escape, b).
      After the updates of the tick. A button is called by its name, or else by its words; the others need a name. */
  on_ui?(event: UIEvent): void;
  /** Something that can move came within 2 cm of this entity's collider, or into its sensor. */
  on_enter?(other: Entity): void;
  on_leave?(other: Entity): void;
  /** What entity.send or scene.send sent, after the updates of the tick, in the order of sending. What is sent from here
      is delivered next, in the same tick, at most 8 times over. data is a copy, typed as whatever the sender meant. */
  on_message?(name: string, data: any, from: Entity): void;
  /** What happened at the network table, before update. Also runs while the game is paused, whatever `always` says:
      what it changes in the world then, it changes. What it posts to scripts that stand meanwhile is dropped.
      While a table is open, host or guest, a call that fails (here, in update, ui or anywhere else) is skipped and the
      script stays on; one that fails over and over rests for a second at a time. this.state may then be half changed:
      check what was received first, then change. */
  on_net?(event: NetEvent): void;
  /** What a script by somebody else sent (see authors), after the updates of the tick. */
  on_author?(message: AuthorMessage): void;
  /** What nav.go sent on its way has arrived, at this point on the ground. */
  on_arrive?(at: Vec3): void;
  /** It cannot get there: the nearest it got, and what is in the way. */
  on_no_path?(why: { reason: "blocked" | "gap" | "no_ground_at_from" | "no_ground_at_to" | "stuck" | "target_gone"; nearest: Vec3; blocked_by: Entity[] }): void;
}
/** A script file is `export default script({...})`. */
declare function script<P extends object = {}, S extends object = {}, M extends object = { [name: string]: any }>(definition: ScriptDefinition<P, S> & M & ThisType<ScriptSelf<P, S> & M>): ScriptDefinition<P, S>;

/** Lengths in units of 1/1080 of the picture's height, or "N%". */
type UILength = number | `${number}%`;
/** "#rrggbb", "#rrggbbaa", "rgb(255, 0, 0)" or "rgba(0, 0, 0, 0.55)"; no names such as "red". */
type UIColor = `#${string}` | `rgb(${string})` | `rgba(${string})` | (string & {});
type UIAlign = "stretch" | "flex-start" | "center" | "flex-end" | "baseline";
type UIJustify = "flex-start" | "center" | "flex-end" | "space-between" | "space-around" | "space-evenly";
/** A part of CSS flexbox; `flexDirection` is "row" unless said. */
interface UIStyle {
  flexDirection?: "row" | "column" | "row-reverse" | "column-reverse"; flexWrap?: "nowrap" | "wrap" | "wrap-reverse";
  justifyContent?: UIJustify; alignItems?: UIAlign; alignSelf?: UIAlign | "auto"; alignContent?: UIJustify | "stretch";
  position?: "relative" | "absolute"; display?: "flex" | "none"; overflow?: "visible" | "hidden" | "scroll"; textAlign?: "left" | "center" | "right"; pointerEvents?: "auto" | "none";
  flex?: number; flexGrow?: number; flexShrink?: number; flexBasis?: UILength;
  width?: UILength; height?: UILength; minWidth?: UILength; minHeight?: UILength; maxWidth?: UILength; maxHeight?: UILength;
  margin?: UILength; marginTop?: UILength; marginRight?: UILength; marginBottom?: UILength; marginLeft?: UILength;
  padding?: UILength; paddingTop?: UILength; paddingRight?: UILength; paddingBottom?: UILength; paddingLeft?: UILength;
  top?: UILength; right?: UILength; bottom?: UILength; left?: UILength;
  gap?: UILength; rowGap?: UILength; columnGap?: UILength;
  borderWidth?: number; borderRadius?: number; opacity?: number; fontSize?: number;
  color?: UIColor; backgroundColor?: UIColor; borderColor?: UIColor;
  /** A font file of the project; Noto Sans without it. */
  font?: string;
}
/** How an element looks while it has the focus, the pointer is over it, or is down on it; over its style. */
type UIState = Pick<UIStyle, "color" | "backgroundColor" | "borderColor" | "borderWidth" | "borderRadius" | "opacity">;
/** A screen with something to press is a menu: the mouse is free for it, and scripts without `always` get no input.
    `modal: false` at the root keeps the game going; `modal: true` on a box holds focus and pointer inside it. */
interface UIProps { name?: string; drag?: boolean; drop?: boolean; hovers?: boolean; /** Of an element with overflow "scroll" (it needs a name): stays at the newest while it is there. Every child is laid out, seen or not: give it the last 200 at most. */ stick?: "end"; style?: UIStyle; disabled?: boolean; autofocus?: boolean; modal?: boolean; hover?: UIState; active?: UIState; focus?: UIState }
interface UIElement { readonly kind: "box" | "text" | "button" | "image" | "slider" | "toggle" | "list" | "field" }
/** "change" and "submit" of a field have its text as value. */
/** "drag" of an element with drag: true, once the pointer has gone more than 6 units (less is a "click"): x and y where
    it is, dx and dy since the last one, over the name of what has drop: true under it, over_ui whether anything of a
    screen is; cancelled if the element went or the window lost the input. Move things yourself, from this.state.
    input.pointer.ray is there while it is dragged. "hover" of one with hovers: true, as the pointer comes to rest on it. */
type UIDrag = { kind: "drag"; name: string; phase: "start" | "move" | "end"; x: number; y: number; dx: number; dy: number; over?: string; over_ui: boolean; cancelled?: boolean };
type UIEvent = UIDrag | { kind: "hover"; name: string; phase: "start" | "end" } | { kind: "click"; name: string } | { kind: "change"; name: string; value: any } | { kind: "submit"; name: string; value: string } | { kind: "back" };
type UIChild = UIElement | readonly UIChild[] | false | null | undefined;
declare const ui: {
  box(props?: UIProps, ...children: UIChild[]): UIElement;
  list(props?: UIProps, ...children: UIChild[]): UIElement;
  text(text: string | number, props?: UIProps): UIElement;
  /** A PNG or JPEG of the project, "textures/logo.png"; without a size in the style it has its own. */
  image(src: string, props?: UIProps & { fit?: "contain" | "cover" | "stretch" }): UIElement;
  /** At least 240 wide unless the style has a width or minWidth, with 16 of padding unless it has one. */
  button(label: string, props?: UIProps): UIElement;
  slider(props: UIProps & { value: number; min?: number; max?: number }): UIElement;
  toggle(props: UIProps & { value: boolean }): UIElement;
  /** A line to type into, or lines with multiline (Shift+Enter a new one, Enter submits). The text is value: keep it in
      this.state from "change", and set "" to clear. secret: dots on the screen; the
      engine keeps the text (value is not looked at, give "") until a submit or until the field goes, and it is not in ui.tree,
      recordings or saved games. Use e.value when you hear it, and do not keep it in this.state, which saved games hold.
      While it has the keyboard (clicked, Tab, autofocus in a menu, ui.focus) the game gets no actions; Escape or a click
      elsewhere takes it back. max_length is in characters, 1000 if not said. At least 320 wide unless the style has a
      width or minWidth, with 8 of padding unless it has one. */
  field(props: UIProps & { name: string; value: string; placeholder?: string; max_length?: number; multiline?: boolean; secret?: boolean }): UIElement;
};
declare const aether: {
  /** A command of the engine, on the running scene. Fails by throwing. */
  call<K extends keyof Commands>(command: K, ...args: {} extends Commands[K]["args"] ? [args?: Commands[K]["args"]] : [args: Commands[K]["args"]]): Commands[K]["result"];
};
declare const console: { log(...values: unknown[]): void; warn(...values: unknown[]): void; error(...values: unknown[]): void };
