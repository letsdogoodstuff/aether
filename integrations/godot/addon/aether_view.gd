extends Node
# Aether's light for one viewport of any Godot scene. Godot draws every surface with the materials it has, but without light, in a
# viewport of its own; the class AetherLight lights them with rays; the game's viewport shows that and draws everything see-through over it:
# markers, flames, rain, labels, menus. The game keeps its camera, its nodes and its lamps. What is shown is one picture old.
#
# A node may say how it is treated with set_meta("aether", ...): "paint" lit by Aether, "behind" painted, but as the background,
# "over" drawn by Godot on top, "native" drawn with Godot's own light yet present for rays, "off" not at all.
const LIT := 1 << 19        # the visual layer of what Aether lights
const LAMPS := 1 << 18      # and of the lamps that it does that with: Godot draws no shadow maps for them
const OVER := 1 << 17       # native drawings on channels used by GridMaps or masked decals
const EMIT := 1 << 16       # emitter-only camera, no ambient light
const SURFACE := 12        # matches AetherLight::place_painted
const EVERYTHING := 0xFFFFF
const SKY_WARMUP := 3      # Give Godot time to paint a new sky before baking it.
const HOST := EVERYTHING & ~(LIT | LAMPS | OVER | EMIT)
const INSTANCE := 16
const DETAIL_TEXTURES := true
# A real bounded response has a green (upper) limit of at least one.
# Godot's named transparent colour is white with zero alpha.
const NO_DETAIL_RESPONSE := Color(0,0,0,0)
const COPY := """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D color;
layout(set = 0, binding = 1) uniform sampler2D depth;
layout(set = 0, binding = 2) uniform sampler2D normal;
layout(set = 0, binding = 3) uniform sampler2D motion;
layout(set = 0, binding = 4) uniform sampler2D solid;
layout(set = 0, binding = 5, rgba16f) uniform restrict image2D to_color;
layout(set = 0, binding = 6, r32f) uniform restrict image2D to_depth;
layout(set = 0, binding = 7, rgba8) uniform restrict writeonly image2D to_normal;
layout(set = 0, binding = 8, rg16f) uniform restrict writeonly image2D to_motion;
layout(push_constant) uniform Push { vec4 lens; vec4 jitter; vec4 ambient; } push;
float along(float d) { return push.jitter.z != 0.0 ? push.lens.w - d * (push.lens.w - push.lens.z) : push.lens.z * push.lens.w / (push.lens.z + d * (push.lens.w - push.lens.z)); }
vec3 place(ivec2 p, vec2 size) {
	vec2 at = (vec2(p) + 0.5 + push.jitter.xy) / size * 2.0 - 1.0;
	float z = along(texelFetch(depth, clamp(p, ivec2(0), ivec2(size) - 1), 0).r);
	return vec3(vec2(at.x, -at.y) * push.lens.xy * (push.jitter.z != 0.0 ? 1.0 : z), -z);
}
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy), size = imageSize(to_depth);
	if (any(greaterThanEqual(p, size))) return;
	float d = texelFetch(depth, p, 0).r;
	vec4 n = texelFetch(normal, p, 0);
	// Water writes its depth, but Godot keeps the normal of what lies below: take it from the shape.
	if (d > texelFetch(solid, p, 0).r) {
		vec3 c = place(p, vec2(size)), r = place(p + ivec2(1, 0), vec2(size)), l = place(p - ivec2(1, 0), vec2(size));
		vec3 u = place(p - ivec2(0, 1), vec2(size)), b = place(p + ivec2(0, 1), vec2(size));
		vec3 x = abs(r.z - c.z) < abs(c.z - l.z) ? r - c : c - l, y = abs(u.z - c.z) < abs(c.z - b.z) ? u - c : c - b;
		n = vec4(normalize(cross(x, y)) * 0.5 + 0.5, 0.06 * 127.0 / 255.0);
	}
	// Shadow rays leave a surface along its normal. Leaves often have normals that lie in the leaf itself: the rounding of
	// the picture then decides which side a ray starts on, and the leaf blinks. Lift such a normal out of what is seen.
	else if (d > 0.0) {
		vec3 c = place(p, vec2(size)), r = place(p + ivec2(1, 0), vec2(size)), l = place(p - ivec2(1, 0), vec2(size));
		vec3 u = place(p - ivec2(0, 1), vec2(size)), b = place(p + ivec2(0, 1), vec2(size));
		vec3 x = r - l, y = u - b;
		// Only within one even face. Across an edge the neighbours say nothing about this one.
		if (abs(r.z + l.z - 2.0 * c.z) < 0.1 * length(x) && abs(u.z + b.z - 2.0 * c.z) < 0.1 * length(y)) {
			vec3 face = normalize(cross(x, y)), m = normalize(n.xyz * 2.0 - 1.0);
			float out_of = dot(m, face);
			if (out_of < 0.1) n.xyz = normalize(m + face * (0.1 - out_of)) * 0.5 + 0.5;
		}
	}
	if (d > 0.0 && length(place(p, vec2(size))) > 0.9 * push.lens.w) d = 0.0;  // a backdrop
	vec4 paint = texelFetch(color, p, 0);
	// Only use glow from the same fragment. The emitter-only pass can see
	// lamps behind walls and under a transparent surface that writes depth.
	ivec2 bottom = p + ivec2(0, size.y);
	vec3 glow = vec3(0.0);
	if (push.jitter.w > 0.0 && d > 0.0 && abs(imageLoad(to_depth, p).r - d) <= max(d * 0.00002, 1e-9)) {
		glow = clamp(imageLoad(to_color, bottom).rgb, vec3(0.0), max(paint.rgb, vec3(0.0)));
		paint.rgb -= glow;
	}
	vec3 fill = d > 0.0 ? clamp(paint.rgb, vec3(0.0), vec3(1.0)) * push.ambient.rgb : vec3(0.0);
	imageStore(to_color, bottom, vec4(glow + fill, 1.0));
	imageStore(to_color, p, paint);
	imageStore(to_depth, p, vec4(d));
	imageStore(to_normal, p, n);
	imageStore(to_motion, p, texelFetch(motion, p, 0));
}"""
const EMISSION := """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1) uniform sampler2D color;
layout(set = 0, binding = 2, rgba16f) uniform restrict writeonly image2D to_color;
layout(set = 0, binding = 3, r32f) uniform restrict writeonly image2D to_depth;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(to_depth);
	if (any(greaterThanEqual(p, size))) return;
	imageStore(to_color, p + ivec2(0, size.y), texelFetch(color, p, 0));
	imageStore(to_depth, p, texelFetch(depth, p, 0));
}"""
const KEEP := """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1, r32f) uniform restrict writeonly image2D solid;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(solid)))) return;
	imageStore(solid, p, texelFetch(depth, p, 0));
}"""
const SHOW := """shader_type spatial;
render_mode unshaded, shadows_disabled, cull_disabled, depth_draw_always;
uniform sampler2D lit : filter_nearest, repeat_disable;
uniform sampler2D depth : filter_nearest, repeat_disable;
// Each painted texel sampled the surface at its jittered position.
// Native Godot geometry tests at the output pixel centre. Reverse Z
// is affine on a projected plane, including in perspective. Use the
// shallower of the two one-sided slopes, or zero at a silhouette.
uniform vec2 sample_shift;
float planar_slope(float lo, float d, float hi) {
	float a = d-lo, b = hi-d;
	return a*b>0.0 ? sign(a)*min(abs(a),abs(b)) : 0.0;
}
float centre_depth(vec2 uv) {
	ivec2 size = textureSize(depth,0);
	vec2 at = uv*vec2(size);
	ivec2 p = clamp(ivec2(at),ivec2(0),size-1);
	float d = texelFetch(depth,p,0).r;
	if (d<=0.0) return d;
	ivec2 xm = max(p-ivec2(1,0),ivec2(0)), xp = min(p+ivec2(1,0),size-1);
	ivec2 ym = max(p-ivec2(0,1),ivec2(0)), yp = min(p+ivec2(0,1),size-1);
	vec2 slope = vec2(planar_slope(texelFetch(depth,xm,0).r,d,texelFetch(depth,xp,0).r),
	                  planar_slope(texelFetch(depth,ym,0).r,d,texelFetch(depth,yp,0).r));
	return clamp(d+dot(slope,at-(vec2(p)+0.5+sample_shift)),0.0,1.0);
}
void vertex() { POSITION = vec4(VERTEX.xy, 1.0, 1.0); }
void fragment() {
	float d = centre_depth(SCREEN_UV);
	// Draw first in the transparent pass. Forward+ may compile the opaque SDFGI
	// voxelization variant without a depth target, which is invalid for DEPTH on Metal.
	ALPHA = 1.0;
	ALBEDO = textureLod(lit, SCREEN_UV, 0.0).rgb;
	DEPTH = max(d, 1e-12);
	// Godot's fog goes by where the surface is. The sky has its own.
	vec4 p = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, d, 1.0);
	LIGHT_VERTEX = d > 0.0 ? p.xyz / p.w : vec3(0.0, 0.0, -0.001);
}"""


# Copies what Godot has drawn into textures that Aether owns. `keep`: only the depth of what is solid, before anything see-through.
class Tap extends CompositorEffect:
	var keep := false
	var emit := false
	var owner_view
	var pipe := RID()
	var shader := RID()
	var sampler := RID()
	func _init(first: bool, view, dark := false) -> void:
		keep = first
		emit = dark
		owner_view = weakref(view)
		effect_callback_type = EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT if first else EFFECT_CALLBACK_TYPE_POST_TRANSPARENT
		access_resolved_color = true
		access_resolved_depth = true
		needs_normal_roughness = not emit
		needs_motion_vectors = not emit
	func _render_callback(_type: int, data: RenderData) -> void:
		var view = owner_view.get_ref()
		if not view or not view.on or view.lens.is_empty():  # no camera yet: begun after this picture's _process
			return
		var rd := RenderingServer.get_rendering_device()
		var buffers := data.get_render_scene_buffers() as RenderSceneBuffersRD
		var size := buffers.get_internal_size()
		if size != view.drawn or (not emit and not buffers.has_texture("forward_clustered","normal_roughness")):
			return
		if not pipe.is_valid():
			var source := RDShaderSource.new()
			source.source_compute = EMISSION if emit else KEEP if keep else COPY
			shader = rd.shader_create_from_spirv(rd.shader_compile_spirv_from_source(source))
			pipe = rd.compute_pipeline_create(shader)
			sampler = rd.sampler_create(RDSamplerState.new())
		var from: Array[RID] = [buffers.get_depth_texture()]
		var to: Array = [view.solid]
		if emit:
			from.append(buffers.get_color_texture())
			to = [view.painted[view.next][0],view.painted[view.next][1]]
		elif not keep:
			from = [buffers.get_color_texture(),buffers.get_depth_texture(),buffers.get_texture("forward_clustered","normal_roughness"),buffers.get_velocity_texture(),view.solid]
			to = view.painted[view.next]
		var uniforms: Array[RDUniform] = []
		for texture in from:
			var u := RDUniform.new()
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
			u.binding = uniforms.size()
			u.add_id(sampler)
			u.add_id(texture)
			uniforms.append(u)
		for texture: RID in to:
			var u := RDUniform.new()
			u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
			u.binding = uniforms.size()
			u.add_id(texture)
			uniforms.append(u)
		var list := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(list,pipe)
		rd.compute_list_bind_uniform_set(list,UniformSetCacheRD.get_cache(shader,0,uniforms),0)
		if not keep and not emit:
			var push := PackedFloat32Array(view.lens)
			push[7] = 1.0 if view.got_glow else 0.0
			view.got_glow = false
			rd.compute_list_set_push_constant(list,push.to_byte_array(),push.size()*4)
		@warning_ignore("integer_division")
		rd.compute_list_dispatch(list,(size.x+7)/8,(size.y+7)/8,1)
		rd.compute_list_end()
		if emit:
			view.got_glow = true
		elif not keep:
			view.arrived = true
	func free_all() -> void:
		enabled = false
		var rd := RenderingServer.get_rendering_device()
		for id in [pipe,shader,sampler]:
			if id.is_valid():
				rd.free_rid(id)
		pipe = RID()
		shader = RID()
		sampler = RID()


var _style := "Realistic"
var _tuning := {}
var on := false
var problem := ""
var camera: Camera3D          # the game's own
var environment: Environment  # what lights the scene: its sky. Set by the game whenever it is another object
var radiance := true          # bounced light and reflections; false: direct and sky, optional local fill
var using_radiance := false   # actual path for the current camera, updated at the frame boundary
var measure_host := false    # opt in to host_times(); never reads back a texture or waits for timings
var _spent := {}
var native_palettes := true  # disable to compare with the packed pose() reference
var _can_sample_skin := false
var _skin_sample := 0
var native_follow := true    # disable to compare against the unfiltered walk
var _can_filter := false
var _average_base_flag := 0
var _follow_entries := PackedInt64Array()  # ordered (object id, first ray row) pairs
var animated_materials := false  # true for painted wind, flowing water or live shader edits
var physical_lamps := false    # light fades with the square of the distance, as in nature and in Unreal, and is as bright as Godot's halfway to the end of a lamp's range
var full_shadows := false      # every lamp casts whole shadows, whatever its own switch, opacity and fade say; aether_no_shadow still counts
var temporal_mipmap_bias := -.5 # equivalent to the automatic offset on a Godot TAA viewport
var emission_spill := 1.0:   # ray-hit brightness only, including reflection of the emitter
	set(value):
		var scale_by := clampf(value,0.,16.)
		if is_finite(scale_by) and scale_by!=emission_spill:
			emission_spill = scale_by
			_dirty = true
var scale := 1.0              # how much of the picture's width and height is drawn
var shaders := ""             # the folder with Aether's compiled shaders
var emits := Callable()       # optional: can this ShaderMaterial ever emit? Used to limit the dark pass.
var look := Callable()        # look.call(node, surface, material) -> {} or {"colors","indices","color","texture","texture_mean","texture_strength","texture_range","texture_saturation","texture_revision","turn","cutoff","vertex_colors","roughness","metallic","glow","glow_vertex_colors","glow_lights","casts","skip"}
var overlays: Array[Material] = []  # passes on top of painted materials that are markers, see twin()

# For Tap, on the thread that draws.
var drawn := Vector2i.ZERO
var solid := RID()
var painted := [[],[]]
var got_glow := false
var next := 0
var lens := PackedFloat32Array()
var arrived := false

var _light: Object
var _room: SubViewport
var _eye: Camera3D           # paints
var _dark: SubViewport
var _dark_eye: Camera3D
var _emitters := {}
var _show_eye := RID()       # shows, as the game's camera was a picture ago
var _taps: Array[Tap] = []
var _quad: MeshInstance3D
var _paper := ShaderMaterial.new()
var _lit: Array[Texture2DRD] = []
var _ambient := Vector3.ZERO
var _depths: Array[Texture2DRD] = []
var _wraps: Array[RID] = []
var _index := 0
var _frames := 0
var _cut := true
var _new_world := false
var _jumped := false
var _discard_input := false

var _held_window := RID()
var _window_mode := RenderingServer.VIEWPORT_UPDATE_DISABLED
var _pending_holds := 0
var _hard_cut := false
var _solid := []
var _now := {}               # the view being painted
var _size := Vector2i.ZERO
var _nodes := {}             # instance id -> what is known of a node
var _rigs := {}
var _batches := {}
# Opt-in, rigid world-space meshes. Rendering and scene ownership stay separate.
var _static_sets := {}
var _regroup := {}
var _grids := {}
var _csg := {}
var _native := {}
var _comments := RegEx.create_from_string("(?s)/\\*.*?\\*/|//[^\\n]*")
var _custom_light := RegEx.create_from_string("\\bvoid\\s+light\\s*\\(")
var _alpha := RegEx.create_from_string("\\bALPHA\\s*=(?!=)")
var _lamps := {}
var _decals := {}
var native_decals := true  # disable to compare with the full projection scan
var _watched_mask := -1
var _receivers := 0
var _projected_light := 0
var _moving_projection := false
var _queue: Array[int] = []
var _meshes := {}            # mesh id, revision and surface -> number in Aether
var _mesh_users := {}        # resource id -> owners and geometry revision
var _edited_meshes := {}     # coalesced Mesh.changed notifications
var _pictures := {}
var _picture_keys := {}
var _picture_rows := {}
var _retiring_images := {}  # explicit revisions await reattachment in the same refresh
var _refreshing := false
var _surfaces := PackedFloat32Array()
var _surface_ids := {}
var _surface_keys := {}
var _surface_rows := {}
var _texture_gain := {}      # dynamic surface slot -> multiplier for normalized albedo
var _free_surfaces: Array[int] = []
var _places := PackedFloat32Array()
var _dirty := false
var _anchor_id := 0
var _origin := Vector3.ZERO
var _sky_key := 0
var _sky_wait := 0
var _sky_room: Environment
var _fallback := Environment.new()
var _seen := {}
var _before := {}
var _pool: Array[int] = []
var _row_mesh := {}
var _row_key := {}
var _uses := {}
var _smooth := []            # the viewport's own smoothing: Aether's picture is smooth already
var _turn := 0


static func available() -> bool:
	return OS.get_name()=="macOS" and Engine.get_version_info().hex>=0x040800 and ClassDB.class_exists("AetherLight") \
		and RenderingServer.get_rendering_device()!=null and RenderingServer.get_current_rendering_method()=="forward_plus" \
		and RenderingServer.get_current_rendering_driver_name().to_lower()=="metal" \
		and ClassDB.class_has_method("AetherLight","place_painted") \
		and ClassDB.class_has_method("AetherLight","pose") and ClassDB.class_has_method("AetherLight","batch") \
		and ClassDB.class_has_method("AetherLight","remove_picture") and ClassDB.class_has_method("AetherLight","lamp_stride") \
		and ClassDB.class_has_method("AetherLight","image_status") and ClassDB.class_has_method("AetherLight","sample_offset")


func begin(view_camera: Camera3D) -> bool:
	problem = ""
	if not is_inside_tree() or not is_instance_valid(view_camera) or not view_camera.is_inside_tree() or view_camera.get_viewport()!=get_viewport():
		problem = "The Aether view needs a live camera in its viewport"
		return false
	camera = view_camera
	process_priority = 1000
	if on:
		return true
	if not ClassDB.class_exists("AetherLight"):
		problem = "Aether's add-on is not here"
		return false
	if not available():
		problem = "Aether requires macOS, Metal, Godot 4.8 Forward+ and the matching library"
		return false
	_light = ClassDB.instantiate("AetherLight")
	_can_sample_skin = _light.has_method(&"pose_skeleton")
	_can_filter = _light.has_method(&"follow_candidates")
	# Older libraries ignore all material flags on an unknown mask.
	_average_base_flag = ClassDB.class_get_integer_constant(&"AetherLight",&"RAY_BASE_AVERAGE") \
		if ClassDB.class_has_integer_constant(&"AetherLight",&"RAY_BASE_AVERAGE") else 0
	if _light.lamp_stride()!=25:
		problem = "The native library and script use different light layouts"
		_light = null
		return false
	_smooth = [get_viewport().use_taa,get_viewport().msaa_3d,get_viewport().screen_space_aa]
	_make_room()
	on = true
	if not _resize():
		end()
		return false
	var clock := Time.get_ticks_msec()
	var tree := get_tree()
	tree.node_added.connect(_added)
	RenderingServer.frame_pre_draw.connect(_send_geometry)
	for node in tree.root.find_children("*","VisualInstance3D",true,false):
		_added(node)
	for grid in tree.root.find_children("*","GridMap",true,false):
		_added(grid)
	prepare_geometry()
	print_verbose("Aether knows the scene after ",Time.get_ticks_msec()-clock," ms: ",_nodes.size()," nodes, ",_meshes.size()," meshes, ",_lamps.size()," lamps")
	return true


func end() -> void:
	_resume_window()
	_pending_holds = 0
	_hard_cut = false
	_anchor_id = 0
	_origin = Vector3.ZERO
	if not _light:
		return
	on = false
	if get_tree().node_added.is_connected(_added):
		get_tree().node_added.disconnect(_added)
	if RenderingServer.frame_pre_draw.is_connected(_send_geometry):
		RenderingServer.frame_pre_draw.disconnect(_send_geometry)
	var view := get_viewport()
	view.use_taa = _smooth[0]
	view.msaa_3d = _smooth[1]
	view.screen_space_aa = _smooth[2]
	if is_instance_valid(camera):
		RenderingServer.viewport_attach_camera(view.get_viewport_rid(),camera.get_camera_rid())
	for id: int in _nodes:
		_watch_mesh(_nodes[id],null)
		_release_emission(_nodes[id])
		var node := instance_from_id(id) as VisualInstance3D
		if node:
			node.layers = _nodes[id].layers
			_disconnect_exit(node,id)
			for twin: Node in _nodes[id].twins:
				twin.queue_free()
	for id: int in _grids:
		_disconnect_exit(instance_from_id(id),id)
		_clear_grid(_grids[id])
	for id: int in _decals:
		_disconnect_exit(instance_from_id(id),id)
		_restore_decal(id)
	_decals.clear()
	_watched_mask = -1
	_receivers = 0
	_projected_light = 0
	_moving_projection = false
	for id: int in _lamps:
		var lamp := instance_from_id(id) as Light3D
		if lamp:
			lamp.layers = _lamps[id]
			_disconnect_exit(lamp,id)
	for shader_material: ShaderMaterial in _before:
		shader_material.shader = _before[shader_material]
	_before.clear()
	_seen.clear()
	_nodes.clear()
	_follow_entries.clear()
	_can_filter = false
	_grids.clear()
	_csg.clear()
	_batches.clear()
	_static_sets.clear()
	_regroup.clear()
	_rigs.clear()
	_can_sample_skin = false
	_skin_sample = 0
	_native.clear()
	_emitters.clear()
	_lamps.clear()
	_queue.clear()
	_meshes.clear()
	_mesh_users.clear()
	_edited_meshes.clear()
	_pictures.clear()
	_picture_keys.clear()
	_picture_rows.clear()
	_retiring_images.clear()
	_refreshing = false
	_surface_ids.clear()
	_surface_rows.clear()
	_texture_gain.clear()
	_surface_keys.clear()
	_free_surfaces.clear()
	_surfaces.clear()
	_places.clear()
	_pool.clear()
	_row_mesh.clear()
	_row_key.clear()
	_uses.clear()
	_solid.clear()
	_sky_key = 0
	_sky_wait = 0
	_ambient = Vector3.ZERO
	_now.clear()
	_quad.queue_free()
	_room.queue_free()
	for texture: Texture2DRD in _lit + _depths:
		texture.texture_rd_rid = RID()
	_lit.clear()
	_depths.clear()
	_paper = ShaderMaterial.new()
	RenderingServer.free_rid(_show_eye)
	_release()
	for tap in _taps:
		tap.free_all()
	_taps.clear()
	_light.stop()
	_light = null
	using_radiance = false
	_size = Vector2i.ZERO
	_frames = 0
	next = 0
	drawn = Vector2i.ZERO
	arrived = false
	_discard_input = false
	_dirty = false
	lens.clear()


func _exit_tree() -> void:
	end()


func _make_room() -> void:
	_room = SubViewport.new()
	_room.name = "Aether paints here"
	_room.positional_shadow_atlas_size = 0
	_room.gui_disable_input = true
	_room.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	_room.world_3d = get_viewport().find_world_3d()
	add_child(_room)
	_eye = Camera3D.new()
	_eye.cull_mask = LIT
	var compositor := Compositor.new()
	_taps = [Tap.new(true,self),Tap.new(false,self)]
	var effects: Array[CompositorEffect] = []
	effects.assign(_taps)
	compositor.compositor_effects = effects
	_eye.compositor = compositor
	_sky_room = Environment.new()
	_eye.environment = _sky_room
	_room.add_child(_eye)
	# A nested viewport renders first. Draw only emissive geometry against black
	# with the original materials, skinning and UVs. No author shader is rewritten.
	_dark = SubViewport.new()
	_dark.name = "Aether emission"
	_dark.world_3d = _room.world_3d
	_dark.positional_shadow_atlas_size = 0
	_dark.gui_disable_input = true
	_dark.render_target_update_mode = SubViewport.UPDATE_DISABLED
	_room.add_child(_dark)
	_dark_eye = Camera3D.new()
	_dark_eye.cull_mask = EMIT
	_dark_eye.environment = Environment.new()
	_dark_eye.environment.background_mode = Environment.BG_COLOR
	_dark_eye.environment.background_color = Color.BLACK
	_dark_eye.environment.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	_dark_eye.environment.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	_dark_eye.compositor = Compositor.new()
	var glow := Tap.new(false,self,true)
	_taps.append(glow)
	_dark_eye.compositor.compositor_effects = [glow]
	_dark.add_child(_dark_eye)
	_show_eye = RenderingServer.camera_create()
	RenderingServer.camera_set_cull_mask(_show_eye,EVERYTHING & ~LIT & ~LAMPS)
	var sheet := QuadMesh.new()
	sheet.size = Vector2(2,2)
	_paper.shader = Shader.new()
	_paper.shader.code = SHOW
	_paper.render_priority = -128  # first of all: other things lie on it
	_quad = MeshInstance3D.new()
	_quad.name = "Aether's picture"
	# The full-screen paper writes scene depth. Keep decals off this final
	# unshaded draw or Godot can paint them a second time in camera space.
	_quad.layers = OVER
	_quad.mesh = sheet
	_quad.material_override = _paper
	_quad.extra_cull_margin = 16384
	_quad.ignore_occlusion_culling = true
	_quad.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	_quad.gi_mode = GeometryInstance3D.GI_MODE_DISABLED
	_quad.set_meta("aether","over")
	add_child(_quad)
	_quad.hide()
	if _lit.is_empty():
		for i in 2:
			_lit.append(Texture2DRD.new())
			_depths.append(Texture2DRD.new())


func _release() -> void:
	var rd := RenderingServer.get_rendering_device()
	for id in _wraps:
		if id.is_valid():
			rd.free_rid(id)
	_wraps.clear()
	solid = RID()
	got_glow = false
	painted = [[],[]]


# Aether combines jittered images itself. Godot's implicit TAA mip bias is
# therefore absent in both paint cameras. Scale compensation alone leaves
# lettering soft even at native resolution. Never bias the host or overlays.
func _paint_mipmaps() -> void:
	var bias := get_viewport().texture_mipmap_bias + temporal_mipmap_bias
	bias += log(float(drawn.x)/_size.x)/log(2.0)
	bias = clampf(bias,-16.,16.)
	if not is_equal_approx(_room.texture_mipmap_bias,bias) or not is_equal_approx(_dark.texture_mipmap_bias,bias):
		_room.texture_mipmap_bias = bias
		_dark.texture_mipmap_bias = bias
		jump()


func _resize() -> bool:
	var size := Vector2i(get_viewport().get_visible_rect().size)
	var window := get_viewport() as Window
	if window:
		size = window.size
	elif get_viewport() is SubViewport:
		size = (get_viewport() as SubViewport).size
	var key := Vector2i(size.x,size.y)
	if size.x<16 or size.y<16:
		return true
	# Radiance uses perspective rays. A map or tactical camera can still
	# trace direct shadows. Keep the requested quality for the return trip.
	var bounce := radiance and camera.projection!=Camera3D.PROJECTION_ORTHOGONAL
	if key==_size and using_radiance==bounce:
		_paint_mipmaps()
		return true
	for texture: Texture2DRD in _lit + _depths:
		texture.texture_rd_rid = RID()
	_release()
	_hide_picture()
	var rd := RenderingServer.get_rendering_device()
	var queue := rd.get_driver_resource(RenderingDevice.DRIVER_RESOURCE_COMMAND_QUEUE,RID(),0)
	if not _light.start(shaders,queue,size.x,size.y,bounce,scale):
		problem = _light.problem()
		return false
	if not _submit_style():
		problem = "The native library cannot use this lighting style. Install the matching Aether kit."
		return false
	_size = key
	using_radiance = bounce
	drawn = _light.drawn()
	_room.size = drawn
	_dark.size = drawn
	_paint_mipmaps()
	var kinds := [RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT,RenderingDevice.DATA_FORMAT_R32_SFLOAT,RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM,
		RenderingDevice.DATA_FORMAT_R16G16_SFLOAT,RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT]
	for set_index in 2:
		for i in 5:
			var lit := i==4
			var usage := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | (RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT if lit else RenderingDevice.TEXTURE_USAGE_STORAGE_BIT) | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
			var extent := size if lit else drawn
			if i==0:
				extent.y *= 2  # emission occupies the lower plane of the shared color texture
			var id := rd.texture_create_from_extension(RenderingDevice.TEXTURE_TYPE_2D,kinds[i],RenderingDevice.TEXTURE_SAMPLES_1,usage,_light.texture(set_index,i),extent.x,extent.y,1,1)
			_wraps.append(id)
			if lit:
				_lit[set_index].texture_rd_rid = id
			else:
				painted[set_index].append(id)
				if i==1:
					_depths[set_index].texture_rd_rid = id
	var format := RDTextureFormat.new()
	format.format = RenderingDevice.DATA_FORMAT_R32_SFLOAT
	format.width = drawn.x
	format.height = drawn.y
	format.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	solid = rd.texture_create(format,RDTextureView.new())
	_wraps.append(solid)
	_cut = true
	return true


# ---- what is in the scene

func _added(node: Node) -> void:
	if (node is VisualInstance3D or node is GridMap) and not _room.is_ancestor_of(node):
		_queue.append(node.get_instance_id())


# Looks at a node again after its mesh, its materials or its meta "aether" changed.
func refresh(node: Node) -> void:
	for child: Node in [node] + node.find_children("*","VisualInstance3D",true,false) + node.find_children("*","GridMap",true,false):
		_added(child)


## Finish the currently queued ray geometry on the main thread at a loading
## boundary. Reading a newly streamed mesh can wait for the rendering queue.
## Doing the batch together avoids paying that wait on hundreds of frames.
## Pose uploads, static joins and Metal submission still use frame_pre_draw.
## A late addition from a callback leaves another batch pending.
func prepare_geometry() -> bool:
	if not on or not is_instance_valid(camera) or not camera.is_inside_tree():
		return false
	if _edited_meshes or not _queue.is_empty() or not _solid.is_empty():
		_drain(0)
	return _edited_meshes.is_empty() and _queue.is_empty() and _solid.is_empty()


# Keep one signal connection per mesh, without retaining either the mesh or
# its owners. A replacement can release the previous resource before we run.
func _watch_mesh(known: Dictionary, mesh: Mesh) -> void:
	var next := mesh.get_instance_id() if mesh else 0
	var old: int = known.mesh
	if old==next:
		return
	if old:
		var owners: Dictionary = _mesh_users[old].owners
		owners.erase(known.id)
		if owners.is_empty():
			var previous := instance_from_id(old) as Mesh
			if previous:
				previous.changed.disconnect(_mesh_changed.bind(old))
			_mesh_users.erase(old)
			_edited_meshes.erase(old)
	known.mesh = next
	if mesh:
		if not _mesh_users.has(next):
			_mesh_users[next] = {"owners":{},"revision":0}
			mesh.changed.connect(_mesh_changed.bind(next))
		_mesh_users[next].owners[known.id] = true


func _mesh_changed(id: int) -> void:
	_edited_meshes[id] = true


# Who sees a node is settled at once. What rays need of it takes longer, and follows a few at a time.
# A zero budget is reserved for an explicit synchronous load.
func _drain(most: int) -> void:
	if _edited_meshes:
		# A queued deletion may keep the old upload alive until end of frame.
		# Give the edited geometry a fresh shared key even in that case.
		var changed := {}
		for id: int in _edited_meshes:
			var item: Dictionary = _mesh_users[id]
			item.revision += 1
			changed.merge(item.owners)
		_edited_meshes.clear()
		for id in _queue: changed.erase(id)
		for id: int in changed: _queue.append(id)
	_refreshing = true
	while not _queue.is_empty():
		var node := instance_from_id(_queue.pop_back()) as Node3D
		if node and node.is_inside_tree() and not node.is_queued_for_deletion() and node.get_world_3d()==_room.world_3d:
			if node is GridMap:
				_grid(node,node.get_meshes())
			elif node is Decal:
				var id := node.get_instance_id()
				if not _decals.has(id):
					node.tree_exiting.connect(_gone.bind(id),CONNECT_ONE_SHOT)
					_watched_mask = -1
					_decals[id] = {"node":node,"mask":node.cull_mask,"applied":-1,"visible":-1,"emit":false,"layers":-1}
			elif node is Light3D:
				if not _lamps.has(node.get_instance_id()):
					_lamps[node.get_instance_id()] = node.layers
					node.tree_exiting.connect(_gone.bind(node.get_instance_id()),CONNECT_ONE_SHOT)
				node.layers = LAMPS
			elif node is GeometryInstance3D:
				_learn(node)
	var project_start := Time.get_ticks_usec() if measure_host else 0
	_projections()
	if measure_host: _interval("projections", project_start)
	var start := Time.get_ticks_usec()
	while not _solid.is_empty() and (most==0 or Time.get_ticks_usec()-start < most):
		var node := instance_from_id(_solid.pop_back()) as GeometryInstance3D
		if node and node.is_inside_tree() and _nodes.has(node.get_instance_id()):
			_trace(node,_nodes[node.get_instance_id()])
	_refreshing = false
	# Learning can remove every owner before tracing reattaches even the
	# first one. Hold explicitly versioned images only through this pass.
	if _retiring_images:
		for id: int in _retiring_images:
			if _picture_rows.get(id,-1)==0: _remove_picture(id)
		_retiring_images.clear()


func _shader_way(material: Material) -> String:
	if material is BaseMaterial3D:
		return "over" if material.shading_mode==BaseMaterial3D.SHADING_MODE_UNSHADED else "paint"
	if not material is ShaderMaterial or not material.shader:
		return "paint"
	var shader: Shader = _before.get(material,material.shader)
	var id := shader.get_instance_id()
	if not _seen.has(id):
		var code := _comments.sub(shader.code,"",true)
		var modes := ""
		for part in code.split("render_mode ").slice(1):
			modes += part.get_slice(";",0)+","
		_seen[id] = "over" if "unshaded" in modes or "depth_draw_never" in modes or (_alpha.search(code) and not "TRANSLUCENT" in code and not "ALPHA_SCISSOR_THRESHOLD" in code) else "paint"
		if "unshaded" not in modes and _custom_light.search(code):
			_seen[id] = "native"
		var forget := _forget_shader.bind(id)
		if not shader.changed.is_connected(forget):
			shader.changed.connect(forget,CONNECT_ONE_SHOT)
	return _seen[id]


func _forget_shader(id: int) -> void:
	_seen.erase(id)


func _material(node: GeometryInstance3D, mesh: Mesh, surface: int) -> Material:
	if node.material_override:
		return node.material_override
	if node is MeshInstance3D and node.get_surface_override_material(surface):
		return node.get_surface_override_material(surface)
	return mesh.surface_get_material(surface)


# The optional figure shader is usable without a host callback. A game can
# still override any field in look(). Keep its graphic lift out of ray GI.
static func _figure(material: Material) -> bool:
	return material is ShaderMaterial and material.shader!=null and material.shader.resource_path=="res://addons/aether/aether_figure.gdshader"


static func figure_look(material: ShaderMaterial) -> Dictionary:
	var pigment: Variant = material.get_shader_parameter("pigment")
	var finish: Variant = material.get_shader_parameter("surface")
	var mode: Variant = material.get_shader_parameter("vertex_mode")
	var area: Variant = material.get_shader_parameter("region")
	var blend: Variant = material.get_shader_parameter("amount")
	var mask: Variant = material.get_shader_parameter("cutoff")
	if not pigment is Color: pigment = Color.WHITE
	if not finish is Vector2: finish = Vector2(.8,0.)
	var soft := .58 if area==3 else (.63 if area==4 else .85)
	var rough := lerpf(finish.x,lerpf(soft,.28,finish.y),blend if blend!=null else 1.)
	return {"color":pigment.srgb_to_linear(),"texture":material.get_shader_parameter("pattern"),
		"cutoff":mask if mask!=null and mask>0. else -1.,
		"vertex_colors":mode if mode!=null else 0,"roughness":rough,"metallic":finish.y,"glow_lights":false}


func _emits(material: Material) -> bool:
	if material is BaseMaterial3D:
		return material.emission_enabled
	if material is ShaderMaterial and material.shader:
		if _figure(material):return true
		if emits.is_valid():
			return emits.call(material)
		return material.get_meta("aether_emission","EMISSION" in material.shader.code)
	return false


func _mesh_of(node: GeometryInstance3D) -> Mesh:
	if node is MeshInstance3D:
		return node.mesh
	if node is MultiMeshInstance3D and node.multimesh:
		return node.multimesh.mesh
	if node is CSGShape3D and node.is_root_shape():
		# Godot's evaluated Boolean mesh is local to the root. Do not include its operands.
		var pair: Array = node.get_meshes()
		return pair[1] if pair.size() == 2 else null
	return null


func _learn(node: GeometryInstance3D) -> void:
	var id := node.get_instance_id()
	var mesh := _mesh_of(node)
	if node is CSGShape3D:
		_csg[id] = true
	var way: String = node.get_meta("aether","")
	if way.is_empty():
		way = "over"
		if mesh:
			for i in mesh.get_surface_count():
				var route := _shader_way(_material(node,mesh,i))
				if route=="native":
					way = "native"
					break
				if route=="paint":
					way = "paint"
	var known: Dictionary = _nodes.get(id,{})
	if known.is_empty():
		known = {"id":id,"layers":node.layers,"twins":[],"rows":[],"mesh":0,"at":Transform3D(),"shown":false,"looks":0}
		_nodes[id] = known
		node.tree_exiting.connect(_gone.bind(id),CONNECT_ONE_SHOT)
	_drop(known)
	known.way = way
	_emitters.erase(id)
	if way=="paint" and mesh:
		var glow := PackedInt32Array()
		for i in mesh.get_surface_count():
			if _emits(_material(node,mesh,i)):
				glow.append(i)
		if glow:
			_emitters[id] = true
			if glow.size()<mesh.get_surface_count() and node.get_meta("aether_static_emission",false):
				_separate_emission(node,mesh,known,glow)
	if way=="native":
		_native[id] = true
	else:
		_native.erase(id)
	_route(node,known)
	for twin: Node in known.twins:
		twin.queue_free()
	known.twins.clear()
	_watch_mesh(known,mesh)
	known.looks = _looks(node,mesh)
	known.traced = way in ["paint","native"] and mesh!=null
	if not known.traced:
		return
	_solid.append(id)
	if not node is MeshInstance3D or way=="native":
		return
	for i in mesh.get_surface_count():
		var material := _material(node,mesh,i)
		if material and material.next_pass in overlays:
			var twin := MeshInstance3D.new()
			twin.mesh = mesh
			twin.material_override = material.next_pass
			twin.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
			twin.set_meta("aether","over")
			node.add_child(twin,false,Node.INTERNAL_MODE_BACK)
			known.twins.append(twin)


# Optional for rigid, mixed-material batches such as a street elevation.
# Keep the original surfaces together for rays and the regular color pass.
# Use only the luminous ones in the black room. The regular depth rejects
# any emitter behind a non-emissive occluder. No second ray instance.
func _separate_emission(node: GeometryInstance3D, mesh: Mesh, known: Dictionary, glow: PackedInt32Array) -> void:
	if not node is MeshInstance3D or not mesh is ArrayMesh or node.get_skin_reference() or mesh.get_blend_shape_count():
		return
	if node.material_overlay or not node.visibility_parent.is_empty() or node.cast_shadow==GeometryInstance3D.SHADOW_CASTING_SETTING_SHADOWS_ONLY:
		return
	var surfaces: Array[Dictionary] = []
	for i in glow:
		var data := RenderingServer.mesh_get_surface(mesh.get_rid(),i)
		if data.is_empty(): return
		surfaces.append(data)
	var copy := RenderingServer.mesh_create_from_surfaces(surfaces)
	if not copy.is_valid(): return
	for j in glow.size():
		RenderingServer.mesh_surface_set_material(copy,j,_material(node,mesh,glow[j]).get_rid())
	var light := RenderingServer.instance_create2(copy,node.get_world_3d().scenario)
	RenderingServer.instance_set_layer_mask(light,EMIT)
	RenderingServer.instance_geometry_set_cast_shadows_setting(light,RenderingServer.SHADOW_CASTING_SETTING_OFF)
	RenderingServer.instance_set_custom_aabb(light,mesh.get_aabb() if node.custom_aabb==AABB() else node.custom_aabb)
	RenderingServer.instance_set_extra_visibility_margin(light,node.extra_cull_margin)
	# Hard cutoffs are driven by _follow alongside the ray rows. A second
	# independent hysteresis here can leave the glow behind after a switch.
	if node.visibility_range_fade_mode!=GeometryInstance3D.VISIBILITY_RANGE_FADE_DISABLED:
		RenderingServer.instance_geometry_set_visibility_range(light,node.visibility_range_begin,node.visibility_range_end,
			node.visibility_range_begin_margin,node.visibility_range_end_margin,int(node.visibility_range_fade_mode) as RenderingServer.VisibilityRangeFadeMode)
	RenderingServer.instance_set_transform(light,node.global_transform)
	RenderingServer.instance_set_visible(light,node.is_visible_in_tree())
	known.emission_instance = light
	known.emission_mesh = copy


func _release_emission(known: Dictionary) -> void:
	if known.has("emission_instance"):
		RenderingServer.free_rid(known.emission_instance)
		RenderingServer.free_rid(known.emission_mesh)
		known.erase("emission_instance")
		known.erase("emission_mesh")


func _trace(node: GeometryInstance3D, known: Dictionary) -> void:
	if not known.traced or known.rows:
		return
	var mesh := _mesh_of(node)
	if not mesh:
		return
	if known.mesh!=mesh.get_instance_id():
		# Replaced after discovery but before the incremental upload.
		_queue.append(known.id)
		return
	if node is MultiMeshInstance3D and node.multimesh.transform_format!=MultiMesh.TRANSFORM_3D:
		return
	known.tint = []
	for i in mesh.get_surface_count():
		var material := _material(node,mesh,i)
		if node.cast_shadow==GeometryInstance3D.SHADOW_CASTING_SETTING_OFF and not node.get_meta("aether_rays",true):
			continue
		var row := _row(node,mesh,i,material)
		if row>=0:
			known.rows.append(row)
			known.tint.append(not material is BaseMaterial3D or material.vertex_color_use_as_albedo)
	if known.rows:
		_follow_entries.clear()
		known.slots = PackedInt32Array(known.rows)
		if node is MeshInstance3D and node.get_skin_reference():
			_rigs[node.get_instance_id()] = known
		elif _light.has_method("group_surfaces"):
			var label = node.get_meta("aether_static_group","") if node is MeshInstance3D else ""
			if (label is String or label is StringName) and not String(label).is_empty():
				known.region = StringName(label)
				_static_sets.get_or_add(known.region,{})[known.id] = true
				_regroup[known.region] = true
			elif known.rows.size()>1 and _join_rows(known.rows):
				known.grouped = true
		if node is MultiMeshInstance3D:
			_batches[node.get_instance_id()] = known
			known.batch_count = -1
			_update_batch(node,known)
	known.at = node.global_transform
	known.shown = _in_view_range(node,known.at,camera.get_camera_transform().origin,known.shown)
	if known.has("emission_instance"):
		RenderingServer.instance_set_visible(known.emission_instance,known.shown)
	for row: int in known.rows:
		_place(row,known.at,known.shown)


# A bottom-level acceleration structure can contain several materials, but
# has one transform, shadow flag and intersection mode.
func _join_rows(rows: Array) -> bool:
	var groups := {}
	for row: int in rows:
		var at := row*INSTANCE
		var cutout := _surfaces[int(_places[at+13])*SURFACE+10]>=0
		var key := int(_places[at+15])+2*int(cutout)
		if not groups.has(key): groups[key] = [PackedInt32Array(),PackedInt32Array()]
		groups[key][0].append(row)
		groups[key][1].append(_row_mesh[row])
	var joined := false
	for group: Array in groups.values():
		if group[0].size()>1:
			_light.group_surfaces(group[0],group[1])
			joined = true
	return joined


func _detach(known: Dictionary) -> void:
	if known.erase("grouped"):
		_light.group_surfaces(known.slots,PackedInt32Array())
	if known.has("region"):
		var label: StringName = known.region
		known.erase("region")
		_static_sets[label].erase(known.id)
		if _static_sets[label].is_empty():
			_static_sets.erase(label)
			_regroup.erase(label)
		else:
			_regroup[label] = true


# Delay grouping until all updates are in. A hidden, removed or replaced
# member must leave the shared acceleration structure in that same frame.
func _join_static() -> void:
	for label: StringName in _regroup:
		var sets := {}
		for id: int in _static_sets[label]:
			var known: Dictionary = _nodes[id]
			if known.erase("grouped"):
				_light.group_surfaces(known.slots,PackedInt32Array())
			if known.shown:
				sets.get_or_add(known.at,[]).append_array(known.rows)
				known.grouped = true
		for rows: Array in sets.values(): _join_rows(rows)
	_regroup.clear()


func _looks(node: GeometryInstance3D, mesh: Mesh) -> int:
	if not mesh:
		return 0
	var ids := [mesh.get_instance_id(),node.cast_shadow]
	if node is MeshInstance3D:
		var skin: SkinReference = node.get_skin_reference()
		ids.append(skin.get_instance_id() if skin else 0)
	for i in mesh.get_surface_count():
		var material := _material(node,mesh,i)
		ids.append(material.get_instance_id() if material else 0)
		if material and material.next_pass:
			ids.append(material.next_pass.get_instance_id())
	return hash(ids)


func _disconnect_exit(node: Node, id: int) -> void:
	if node and node.tree_exiting.is_connected(_gone.bind(id)):
		node.tree_exiting.disconnect(_gone.bind(id))


func _gone(id: int) -> void:
	var node := instance_from_id(id)
	if _nodes.has(id):
		if node:
			node.layers = _nodes[id].layers
		_watch_mesh(_nodes[id],null)
		_drop(_nodes[id])
		_nodes.erase(id)
	if _grids.has(id):
		_clear_grid(_grids[id])
		_grids.erase(id)
		_route_layers()
	if _lamps.has(id) and node:
		node.layers = _lamps[id]
	if _decals.has(id):
		_restore_decal(id)
		_decals.erase(id)
		_watched_mask = -1
		_moving_projection = true
	_native.erase(id)
	_emitters.erase(id)
	_csg.erase(id)
	_lamps.erase(id)


func _drop(known: Dictionary) -> void:
	_follow_entries.clear()  # every learn/replacement and exit goes through here
	_release_emission(known)
	_detach(known)
	if _rigs.erase(known.id):
		_light.pose(known.slots,PackedFloat32Array())
	if _batches.erase(known.id):
		for row: int in known.rows:
			_light.batch(row,PackedFloat32Array(),-1,12,false)
		known.erase("buffer")
	for row: int in known.rows:
		var key: String = _row_key[row]
		_uses[key] -= 1
		if _uses[key]==0:
			_light.remove_mesh(_meshes[key])
			_meshes.erase(key)
			_uses.erase(key)
		_places[row*INSTANCE+12] = 0
		_release_surface(int(_places[row*INSTANCE+13]))
		_row_mesh.erase(row)
		_row_key.erase(row)
		_pool.append(row)
		_dirty = true
	known.rows.clear()


func _row(node: GeometryInstance3D, mesh: Mesh, surface: int, material: Material) -> int:
	var given: Dictionary = look.call(node,surface,material) if look.is_valid() else {}
	if _figure(material):given = figure_look(material).merged(given,true)
	if given.get("skip",false) or (mesh is ArrayMesh and mesh.surface_get_primitive_type(surface)!=Mesh.PRIMITIVE_TRIANGLES):
		return -1
	if _clear(material):
		return -1  # rays go through
	var color := Color.WHITE
	var metallic := 0.0
	var roughness := .8
	var glow := Color.BLACK
	var texture: Texture2D
	var glow_texture: Texture2D
	var offset := Color.BLACK
	var cutoff := -1.0
	var turn := Vector4(1,1,0,0)  # of the texture: scale and offset
	if material is BaseMaterial3D:
		color = material.albedo_color.srgb_to_linear()
		texture = material.albedo_texture
		metallic = material.metallic
		roughness = material.roughness
		turn = Vector4(material.uv1_scale.x,material.uv1_scale.y,material.uv1_offset.x,material.uv1_offset.y)
		if material.transparency==BaseMaterial3D.TRANSPARENCY_ALPHA_SCISSOR:
			cutoff = material.alpha_scissor_threshold
		elif material.transparency==BaseMaterial3D.TRANSPARENCY_ALPHA_HASH:
			cutoff = .5
		if material.emission_enabled:
			glow = material.emission.srgb_to_linear()
			glow_texture = material.emission_texture
			if glow_texture and material.emission_operator==BaseMaterial3D.EMISSION_OP_ADD:
				offset = glow
				glow += Color.WHITE
			glow *= material.emission_energy_multiplier
	color = given.get("color",color)
	metallic = given.get("metallic",metallic)
	roughness = given.get("roughness",roughness)
	glow = given.get("glow",glow)
	texture = given.get("texture",texture)
	glow_texture = given.get("glow_texture",glow_texture)
	cutoff = given.get("cutoff",cutoff)
	turn = given.get("turn",turn)
	var colors: PackedColorArray = given.get("colors",PackedColorArray())
	var some: PackedInt32Array = given.get("indices",PackedInt32Array())
	var own: int = given.get("vertex_colors",0)  # 1: linear, 2: sRGB
	if material is BaseMaterial3D and material.vertex_color_use_as_albedo:
		own = 2 if material.vertex_color_is_srgb else 1
	var resource := mesh.get_instance_id()
	var key := "%d %d %d %d %d %s %d" % [resource,_mesh_users[resource].revision,surface,hash(colors) if colors else 0,hash(some) if some else 0,turn,own]
	if not _meshes.has(key):
		var arrays := mesh.surface_get_arrays(surface)
		if arrays.is_empty() or not arrays[Mesh.ARRAY_VERTEX] is PackedVector3Array:
			return -1
		var normals = arrays[Mesh.ARRAY_NORMAL]
		if colors.is_empty() and own and arrays[Mesh.ARRAY_COLOR]!=null:
			colors = arrays[Mesh.ARRAY_COLOR]
			if own==2:
				for i in colors.size():
					colors[i] = colors[i].srgb_to_linear()
		var indices = some if some else arrays[Mesh.ARRAY_INDEX]
		var uvs = arrays[Mesh.ARRAY_TEX_UV]
		if uvs!=null and turn!=Vector4(1,1,0,0):
			for i in uvs.size():
				uvs[i] = uvs[i]*Vector2(turn.x,turn.y)+Vector2(turn.z,turn.w)
		var bones = arrays[Mesh.ARRAY_BONES]
		var weights = arrays[Mesh.ARRAY_WEIGHTS]
		_meshes[key] = _light.add_mesh(arrays[Mesh.ARRAY_VERTEX],normals if normals!=null else PackedVector3Array(),indices if indices!=null else PackedInt32Array(),
			uvs if uvs!=null else PackedVector2Array(),colors,
			PackedInt32Array(bones) if bones!=null else PackedInt32Array(),weights if weights!=null else PackedFloat32Array())
	if _meshes[key]==0:
		return -1
	_uses[key] = _uses.get(key,0)+1
	# These choices stay on the surface when update_surface switches the light.
	var flags := (1 if given.get("glow_vertex_colors",false) else 0) | (0 if given.get("glow_lights",true) else 2)
	# Texture scans are often multiplied over vertex paint after dividing by
	# their mean. Fold mix(1, sample / mean, strength) into the existing
	# linear image upload. Ray hits keep the same single filtered lookup.
	var gain := Color.WHITE
	var tint := Color.BLACK
	var response := NO_DETAIL_RESPONSE
	if texture and (given.has("texture_mean") or given.has("texture_strength") or given.has("texture_range")):
		var mean: Color = given.get("texture_mean",Color.WHITE)
		var amount: float = given.get("texture_strength",1.)
		amount = clampf(amount,0.,1.) if is_finite(amount) else 1.
		if given.has("texture_range") and not _light.has_method("add_detail_picture"):
			# Keep neutral paint (and cutout coverage) with an older library.
			# Falling back to an unbounded gain would blow out dark scans.
			amount = 0.
		if amount==0. and cutoff<0.:
			texture = null
		elif given.has("texture_range") and _light.has_method("add_detail_picture"):
			# Limit specular flecks from a dark scan before making the mip
			# chain. Retain one pigment multiplier, no extra ray samples.
			var limits: Vector2 = given.texture_range
			var sat: float = given.get("texture_saturation",1.)
			response = Color(clampf(limits.x,0.,1.) if is_finite(limits.x) else 0.,
				clampf(limits.y,1.,16.) if is_finite(limits.y) else 1.,
				clampf(sat,0.,1.) if is_finite(sat) else 1.,amount)
			tint = mean
			for channel in 3:
				tint[channel] = clampf(mean[channel],.003,1.) if is_finite(mean[channel]) else 1.
				gain[channel] = lerpf(1.,response.g,response.a)
			tint.a = 1.
		else:
			for channel in 3:
				var neutral: float = clampf(mean[channel],.003,1.) if is_finite(mean[channel]) else 1.
				gain[channel] = 1.-amount + amount/neutral
				tint[channel] = neutral*(1.-amount)/maxf(amount,.000001)
	var revision: Variant = int(given.texture_revision) if given.has("texture_revision") else null
	var image_id := _picture(texture,cutoff,tint,response,revision)
	if image_id:
		color *= gain
		if gain!=Color.WHITE: flags |= _average_base_flag
	else:
		gain = Color.WHITE
	var values := PackedFloat32Array([color.r,color.g,color.b,metallic,clampf(roughness,.02,1),glow.r,glow.g,glow.b,
		image_id,_picture(glow_texture,-1.,offset,NO_DETAIL_RESPONSE,revision),cutoff,flags])
	var name_of: Variant = material if given.get("dynamic",false) and material else hash(values)
	if not _surface_ids.has(name_of):
		@warning_ignore("integer_division")
		var slot: int = _surfaces.size()/SURFACE
		if _free_surfaces.is_empty():
			_surfaces.append_array(values)
		else:
			slot = _free_surfaces.pop_back()
			for i in SURFACE:
				_surfaces[slot*SURFACE+i] = values[i]
		_surface_ids[name_of] = slot
		_surface_keys[slot] = name_of
		_surface_rows[slot] = 0
		_retain_images(values)
		if gain!=Color.WHITE and name_of is Material:_texture_gain[slot] = gain
	elif name_of is Material:
		# Refreshing two users of the same dynamic material may never drop
		# its reference count to zero. Rebind the existing slot for both.
		var slot: int = _surface_ids[name_of]
		var n := slot*SURFACE
		if (_surfaces[n+8]!=values[8] or _surfaces[n+9]!=values[9] or _surfaces[n+10]!=values[10]
				or _surfaces[n+11]!=values[11] or _texture_gain.get(slot,Color.WHITE)!=gain):
			# A map can move between the colour and glow channels.
			# Hold the new pair before releasing either old image.
			_retain_images(values)
			_release_images(slot)
			if gain!=Color.WHITE:_texture_gain[slot] = gain
			else:_texture_gain.erase(slot)
			for i in SURFACE:_surfaces[n+i] = values[i]
			_dirty = true
	_surface_rows[_surface_ids[name_of]] += 1
	var row: int
	if _pool.is_empty():
		@warning_ignore("integer_division")
		row = _places.size()/INSTANCE
		_places.resize(_places.size()+INSTANCE)
	else:
		row = _pool.pop_back()
	_places[row*INSTANCE+12] = _meshes[key]
	_places[row*INSTANCE+13] = _surface_ids[name_of]
	_places[row*INSTANCE+14] = row+1
	_places[row*INSTANCE+15] = 1.0 if given.get("casts",node.cast_shadow!=GeometryInstance3D.SHADOW_CASTING_SETTING_OFF) else 0.0
	_row_mesh[row] = _meshes[key]
	_row_key[row] = key
	return row


# Streamed levels may reuse the same material and texture thousands of times.
# Last references release the native CPU data. In-flight frames own their copies.
func _release_surface(slot: int) -> void:
	_surface_rows[slot] -= 1
	if _surface_rows[slot]>0:
		return
	_surface_rows.erase(slot)
	_surface_ids.erase(_surface_keys[slot])
	_surface_keys.erase(slot)
	_texture_gain.erase(slot)
	_free_surfaces.append(slot)
	_release_images(slot)
	for i in SURFACE:
		_surfaces[slot*SURFACE+i] = 0.


func _retain_images(values: PackedFloat32Array) -> void:
	for id in [int(values[8]),int(values[9])]:
		if id: _picture_rows[id] = _picture_rows.get(id,0)+1


func _release_images(slot: int) -> void:
	for i in [8,9]:
		var id := int(_surfaces[slot*SURFACE+i])
		if id==0: continue
		_picture_rows[id] -= 1
		if _picture_rows[id]==0:
			# Unversioned images can be edited in place. A refresh of their
			# last user still reads the source even if the handle is the same.
			if _refreshing and _picture_keys[id].back()!=null:
				_retiring_images[id] = true
			else:
				_remove_picture(id)


func _remove_picture(id: int) -> void:
	_light.remove_picture(id)
	_pictures.erase(_picture_keys[id])
	_picture_keys.erase(id)
	_picture_rows.erase(id)


# Surfaces marked dynamic by look() can follow changes to the game's lighting
# without copying meshes or rebuilding acceleration structures.
func update_surface(material: Material, values: Dictionary) -> void:
	if not _surface_ids.has(material):
		return
	var slot: int = _surface_ids[material]
	var n := slot*SURFACE
	var color: Color = values.get("color",Color(_surfaces[n],_surfaces[n+1],_surfaces[n+2]))
	if values.has("color") and _texture_gain.has(slot):color *= _texture_gain[slot]
	var glow: Color = values.get("glow",Color(_surfaces[n+5],_surfaces[n+6],_surfaces[n+7]))
	var data := PackedFloat32Array([color.r,color.g,color.b,values.get("metallic",_surfaces[n+3]),
		clampf(values.get("roughness",_surfaces[n+4]),.02,1),glow.r,glow.g,glow.b])
	for k in 8:
		if _surfaces[n+k]!=data[k]:
			_surfaces[n+k] = data[k]
			_dirty = true


func _clear(material: Material) -> bool:
	if material is BaseMaterial3D:
		return material.transparency in [BaseMaterial3D.TRANSPARENCY_ALPHA,BaseMaterial3D.TRANSPARENCY_ALPHA_DEPTH_PRE_PASS]
	return material is ShaderMaterial and material.shader and "#define TRANSLUCENT" in material.shader.code


func _picture(texture: Texture2D, cutoff: float, offset:=Color.BLACK, response:=NO_DETAIL_RESPONSE, revision: Variant=null) -> int:
	if not texture:
		return 0
	var key := [texture.get_instance_id(),cutoff,offset,response,revision]
	if not _pictures.has(key):
		var image := texture.get_image()
		if not image or image.is_empty():
			return 0
		image = image.duplicate()
		if image.is_compressed() and image.decompress()!=OK:
			return 0
		image.clear_mipmaps()
		image.convert(Image.FORMAT_RGBA8)
		var id: int
		if response.g>=1.:
			id = _light.add_detail_picture(image.get_data(),image.get_width(),image.get_height(),cutoff,offset,response)
		else:
			id = _light.add_picture(image.get_data(),image.get_width(),image.get_height(),cutoff,offset)
		if not id:
			return 0
		_pictures[key] = id
		_picture_keys[id] = key
	return _pictures[key]


func _place(row: int, at: Transform3D, shown: bool) -> void:
	var i := row*INSTANCE
	for c in 4:
		var v := at.basis[c] if c<3 else at.origin
		_places[i+c*3] = v.x
		_places[i+c*3+1] = v.y
		_places[i+c*3+2] = v.z
	_places[i+12] = _row_mesh[row] if shown else 0
	_dirty = true


# A Decal has two independent masks. Its own visibility determines whether
# the cluster even contains the projector. Its cull mask selects receivers.
# The projector's base RID is not exposed by Decal in Godot 4.8. Temporarily
# exclude internal layers from a selective cull mask, restoring on detach.
func _restore_decal(id: int) -> void:
	var item: Dictionary = _decals[id]
	var projector: Decal = item.node
	if is_instance_valid(projector):
		RenderingServer.instance_set_layer_mask(projector.get_instance(),projector.layers)
		if projector.cull_mask==item.applied and item.applied!=item.mask:
			projector.cull_mask = item.mask


func _projections() -> void:
	if _decals.is_empty() and not (_receivers or _projected_light):
		return
	var watch := native_decals and _light.has_method("watch_decals")
	var local_edits := false
	var marks: Variant = _decals
	if watch and _watched_mask==camera.cull_mask:
		var edits: PackedInt64Array = _light.moved_decals()
		if edits.is_empty(): return
		if edits[0]!=0:
			local_edits = true
			marks = edits
	var receivers := 0
	var glowing := 0
	for id: int in marks:
		var item: Dictionary = _decals[id]
		var decal: Decal = item.node
		var visible := decal.layers & camera.cull_mask
		var edited: bool = item.applied!=decal.cull_mask
		if edited:
			item.mask = decal.cull_mask
		var mask: int = (item.mask & HOST) if visible else 0
		if mask!=HOST:
			receivers |= mask
		# Godot evaluates a luminous decal on its receiver. Send that
		# receiver to the black room even if its material does not emit.
		# Invisible projectors may keep moving on a hidden animated actor.
		# Only movement that can reach a receiver should break a still image.
		var shown := mask!=0 and decal.is_visible_in_tree()
		var emits := decal.texture_emission!=null and shown
		if emits:
			glowing |= mask
		# A decal can move on a perfectly static receiver. There is then no
		# motion vector or acceleration-structure change to end still averaging.
		var at := decal.global_transform
		if item.get("shown",false)!=shown or (shown and (
				item.get("at")!=at or item.get("tint")!=decal.modulate or item.get("mix")!=decal.albedo_mix
				or item.get("size")!=decal.size or item.get("energy")!=decal.emission_energy)):
			item.at = at
			item.shown = shown
			item.tint = decal.modulate
			item.mix = decal.albedo_mix
			item.size = decal.size
			item.energy = decal.emission_energy
			_moving_projection = true
		if not edited and item.layers==decal.layers and item.emit==emits and item.visible==visible:
			continue
		if shown:
			_moving_projection = true
		item.layers = decal.layers
		item.emit = emits
		item.visible = visible
		var layer := LIT | OVER | (EMIT if emits else 0)
		RenderingServer.instance_set_layer_mask(decal.get_instance(),layer if visible else 0)
		item.applied = HOST | LIT | EMIT if mask==HOST else mask
		if item.applied!=decal.cull_mask:
			decal.cull_mask = item.applied
	# Membership, layer, visibility or a change in emission participation
	# always takes the full pass. Motion never changes the receiver union.
	if local_edits: return
	_watched_mask = camera.cull_mask if watch and _light.watch_decals(PackedInt64Array(_decals.keys())) else -1
	if receivers!=_receivers or glowing!=_projected_light:
		_receivers = receivers
		_projected_light = glowing
		_route_layers()


# Most decals affect all layers. Only a selective decal needs the host bits
# on painted meshes. Exclude these bits from the presentation camera so it
# never draws a second copy. GridMap also owns layer 1 for its original cells.
func _route(node: GeometryInstance3D, known: Dictionary) -> void:
	var mask: int = known.layers
	var painted: bool = known.way in ["paint","behind"]
	var receive := mask & _receivers
	if receive or (not _grids.is_empty() and mask & 1):
		mask |= OVER
	node.layers = (LIT | receive) if painted else mask if known.way in ["over","native"] else 0
	var projected: bool = painted and (known.layers & _projected_light)!=0
	if known.has("emission_instance"):
		RenderingServer.instance_set_layer_mask(known.emission_instance,0 if projected else EMIT | receive)
	if projected or (_emitters.has(known.id) and not known.has("emission_instance")):
		node.layers |= EMIT


func _route_layers() -> void:
	for id: int in _nodes:
		var node := instance_from_id(id) as GeometryInstance3D
		if node:
			_route(node,_nodes[id])


func _clear_grid(grid: Dictionary) -> void:
	for copy in grid.copies:
		if is_instance_valid(copy):
			copy.hide()
			copy.queue_free()
	grid.copies.clear()


func _grid(node: GridMap, cells: Array) -> void:
	var id := node.get_instance_id()
	if not _grids.has(id):
		_grids[id] = {"copies":[]}
		node.tree_exiting.connect(_gone.bind(id),CONNECT_ONE_SHOT)
		if _grids.size()==1:
			_route_layers()
	var grid: Dictionary = _grids[id]
	_clear_grid(grid)
	grid.key = hash(cells)
	var groups := {}
	for index in range(0,cells.size(),2):
		var mesh: Mesh = cells[index+1]
		if mesh:
			if not groups.has(mesh):
				groups[mesh] = []
			groups[mesh].append(cells[index])
	for mesh: Mesh in groups:
		var mm := MultiMesh.new()
		mm.transform_format = MultiMesh.TRANSFORM_3D
		mm.mesh = mesh
		mm.instance_count = groups[mesh].size()
		for i in mm.instance_count:
			mm.set_instance_transform(i,groups[mesh][i])
		var copy := MultiMeshInstance3D.new()
		copy.multimesh = mm
		copy.set_meta("aether_grid",true)
		if node.has_meta("aether"):
			copy.set_meta("aether",node.get_meta("aether"))
		node.add_child(copy,false,Node.INTERNAL_MODE_BACK)
		grid.copies.append(copy)


func _update_batch(node: MultiMeshInstance3D, known: Dictionary) -> void:
	var mm := node.multimesh
	if not mm or mm.transform_format!=MultiMesh.TRANSFORM_3D or not mm.mesh or mm.mesh.get_instance_id()!=known.mesh:
		_queue.append(known.id)
		return
	var count := mm.visible_instance_count if mm.visible_instance_count>=0 else mm.instance_count
	var buffer := mm.buffer if count>0 else PackedFloat32Array()
	var stride := 12 + (4 if mm.use_colors else 0) + (4 if mm.use_custom_data else 0)
	if count==known.batch_count and known.buffer==buffer and known.stride==stride and known.tinted==mm.use_colors:
		return
	known.buffer = buffer
	known.batch_count = count
	known.stride = stride
	known.tinted = mm.use_colors
	for i in known.rows.size():
		_light.batch(known.rows[i],buffer,count,stride,mm.use_colors and known.tint[i])
	_dirty = true


func _track_geometry() -> void:
	# CSG meshes are regenerated after the Boolean operations settle. A GridMap doesn't
	# signal individual cell edits, so check periodically or immediately via refresh().
	for id: int in _csg:
		var node := instance_from_id(id) as CSGShape3D
		if node:
			var mesh := _mesh_of(node)
			if (mesh.get_instance_id() if mesh else 0)!=_nodes[id].mesh:
				_queue.append(id)
	for id: int in _grids:
		var grid := instance_from_id(id) as GridMap
		if grid and (_frames%8)==0:
			var cells := grid.get_meshes()
			if _grids[id].key!=hash(cells):
				_grid(grid,cells)
	for id: int in _batches:
		var node := instance_from_id(id) as MultiMeshInstance3D
		# Godot keeps no copy of a buffer that was set whole. Reading it waits for the graphics card.
		if node and not node.has_meta("aether_grid") and not node.get_meta("aether_still",false):
			_update_batch(node,_batches[id])


# Match the final palette of THIS raster frame, after the AnimationPlayer, deferred
# Skeleton3D updates, skin remapping and skeleton modifiers. No vertex/GPU readback.
func _send_geometry() -> void:
	if not on:
		return
	var mark := Time.get_ticks_usec() if measure_host else 0
	# A callback is a single snapshot even if animation is paused, the game
	# renders twice in a tick, or several meshes share a registered skin.
	_skin_sample += 1
	var direct := native_palettes and _can_sample_skin
	var sample := _skin_sample if _rigs.size()>1 else 0
	for id: int in _rigs:
		var known: Dictionary = _rigs[id]
		var node := instance_from_id(id) as MeshInstance3D
		if not node or not known.shown:
			continue
		var ref := node.get_skin_reference()
		var rid := ref.get_skeleton() if ref else RID()
		if direct:
			if _light.pose_skeleton(known.slots,rid,sample):
				_dirty = true
			continue
		var joints := PackedFloat32Array()
		if rid.is_valid():
			var count := RenderingServer.skeleton_get_bone_count(rid)
			joints.resize(count*12)
			for i in count:
				var t := RenderingServer.skeleton_bone_get_transform(rid,i)
				for c in 4:
					var v := t.basis[c] if c<3 else t.origin
					var n := i*12+c*3
					joints[n]=v.x
					joints[n+1]=v.y
					joints[n+2]=v.z
		if _light.pose(known.slots,joints):
			_dirty = true
	if measure_host: mark = _interval("joints", mark)
	if _dirty:
		if _regroup: _join_static()
		_dirty = false
		_light.place_painted(_ray_places(),_surfaces,emission_spill)
	if measure_host: _interval("scene", mark)


# Express GI, reflections and lamps in the translating frame of a train,
# ship or lift. Its interior keeps the same irradiance cells while the
# scenery passes by. The raster cameras, range tests, overlays and scene
# nodes stay in Godot world space. Rotation remains in world axes.
func set_motion_frame(anchor: Node3D) -> void:
	var id := anchor.get_instance_id() if is_instance_valid(anchor) else 0
	if id == _anchor_id:
		return
	_anchor_id = id
	_dirty = true
	restart()


func _sample_origin() -> void:
	if not _anchor_id and _origin == Vector3.ZERO:
		return
	var next_origin := Vector3.ZERO
	if _anchor_id:
		var anchor := instance_from_id(_anchor_id) as Node3D
		if anchor and anchor.is_inside_tree() and anchor.get_world_3d() == camera.get_world_3d():
			next_origin = anchor.global_position
		else:
			set_motion_frame(null)
	if next_origin != _origin:
		_origin = next_origin
		_dirty = true


func _ray_places() -> PackedFloat32Array:
	if _origin == Vector3.ZERO:
		return _places
	# Never modify the registration table. Static members may not send
	# their transform again for the life of the view.
	var local := _places.duplicate()
	for i in range(0,local.size(),INSTANCE):
		if local[i+12] == 0: continue
		local[i+9] -= _origin.x
		local[i+10] -= _origin.y
		local[i+11] -= _origin.z
	return local


# Tree visibility does not include the distance check made by the renderer.
# Test the transformed bounds center, not the pivot. Offscreen occluders must
# still cast into view. A fading surface remains solid until the fade ends.
func _in_view_range(node: GeometryInstance3D, at: Transform3D, eye: Vector3, was_shown: bool) -> bool:
	if not node.is_visible_in_tree():
		return false
	var near := node.visibility_range_begin
	var far := node.visibility_range_end
	if near<=0. and far<=0.:
		return true
	var bounds := node.custom_aabb
	if bounds==AABB():
		bounds = node.get_aabb()
	var distance := eye.distance_to(at*bounds.get_center())
	var side := 1. if was_shown or node.visibility_range_fade_mode!=GeometryInstance3D.VISIBILITY_RANGE_FADE_DISABLED else -1.
	return (far<=0. or distance<=far+side*node.visibility_range_end_margin) and \
		(near<=0. or distance>=near-side*node.visibility_range_begin_margin)


# Rebuild only when ownership, row assignments or split emitters change.
# All rows of a node have one world transform and visibility. A split
# emitter without any ray rows (-2) still needs the full per-frame check.
func _follow_candidates() -> PackedInt32Array:
	if _follow_entries.is_empty():
		_follow_entries.resize(2*_nodes.size())
		var i := 0
		for id: int in _nodes:
			var known: Dictionary = _nodes[id]
			_follow_entries[i] = id
			_follow_entries[i+1] = known.rows[0] if known.rows else -2 if known.has("emission_instance") else -1
			i += 2
	return _light.follow_candidates(_follow_entries,_places,_turn)


# Everything is looked at each picture for where it is, and by and by for how it looks.
func _follow() -> void:
	var eye := camera.get_camera_transform().origin
	_turn += 1
	var number := 0
	var filtered := native_follow and _can_filter
	var items: Variant = _nodes
	if filtered:
		items = _follow_candidates()
	for key: int in items:
		var id: int = _follow_entries[key*2] if filtered else key
		var known: Dictionary = _nodes[id]
		number = key+1 if filtered else number+1
		var separate := known.has("emission_instance")
		if known.rows.is_empty() and not separate and (number+_turn)%16:
			continue
		var node := instance_from_id(id) as GeometryInstance3D
		if not node:
			continue
		if (number+_turn)%16==0:
			var mesh := _mesh_of(node)
			if _looks(node,mesh)!=known.looks:
				_queue.append(id)
				continue
		if known.rows.is_empty() and not separate:
			continue
		var at := node.global_transform
		var shown := _in_view_range(node,at,eye,known.shown)
		if at!=known.at or shown!=known.shown:
			if known.has("region"):
				if at!=known.at:
					# Once it moves, let this object move on its own. Do not
					# rebuild a whole static structure for each animation tick.
					_detach(known)
					if known.rows.size()>1 and _join_rows(known.rows): known.grouped = true
				else:
					_regroup[known.region] = true
			known.at = at
			known.shown = shown
			if separate:
				RenderingServer.instance_set_transform(known.emission_instance,at)
				RenderingServer.instance_set_visible(known.emission_instance,shown)
			for row: int in known.rows:
				_place(row,at,shown)


func _lamp_rows() -> PackedFloat32Array:
	var out := PackedFloat32Array()
	var air := environment and environment.volumetric_fog_enabled
	for id: int in _lamps:
		var lamp := instance_from_id(id) as Light3D
		if not lamp:
			continue
		# Beams in Godot's own fog need the sun and its shadow map there.
		var layer: int = (_lamps[id] if _grids.is_empty() and not _receivers else OVER) if air and lamp is DirectionalLight3D else LAMPS
		if lamp.layers!=layer:
			lamp.layers = layer
		if not lamp.is_visible_in_tree() or lamp.light_energy<=0:
			continue
		# A local lamp can stand in for a luminous surface whose spill is
		# missing in direct lighting. Never count both in a radiance view.
		if using_radiance and not lamp is DirectionalLight3D and lamp.get_meta(&"aether_direct_only",false):
			continue
		var kind := 0
		var reach := 0.0
		var angle := 0.0
		var radius := lamp.light_size
		var falls := 2.0
		var edge := 1.0
		if lamp is DirectionalLight3D:
			# Zero is intentional. A point source casts a hard edge and needs no
			# stochastic disk samples or penumbra reconstruction.
			radius = deg_to_rad(lamp.light_angular_distance)
		elif lamp is OmniLight3D:
			kind = 1
			reach = lamp.omni_range
			falls = lamp.omni_attenuation
			# A point lamp uses no spot cone. Negative marks an explicit fill.
			if not using_radiance and not lamp.shadow_enabled and lamp.light_indirect_energy>0. and lamp.has_meta(&"aether_fast_fill"):
				var gain: Variant = lamp.get_meta(&"aether_fast_fill")
				if (gain is float or gain is int) and is_finite(gain) and gain>0.:
					edge = -minf(gain,1.)
		else:
			kind = 2
			reach = lamp.spot_range
			angle = lamp.spot_angle
			falls = lamp.spot_attenuation
			edge = 1.0/maxf(.001,lamp.spot_angle_attenuation)
		var at := lamp.global_transform
		var c := lamp.light_color.srgb_to_linear()*lamp.light_energy
		if physical_lamps and kind:
			c *= pow(maxf(reach*.5,.1),2.0-clampf(falls,0.0,2.0))
			falls = 2.0
		# Honoring author-disabled shadows lets light escape a closed fixture. Keep
		# aether_no_shadow for games that disable shadows only on the ray path.
		var opacity := lamp.shadow_opacity if lamp.shadow_enabled else 0.
		if full_shadows:
			opacity = 1.
		if lamp.has_meta("aether_no_shadow"):
			opacity = 0.
		if kind and lamp.distance_fade_enabled:
			var distance := camera.global_position.distance_to(at.origin)
			if distance >= lamp.distance_fade_begin+lamp.distance_fade_length:
				continue
			if distance>lamp.distance_fade_begin:
				c *= 1.-smoothstep(lamp.distance_fade_begin,lamp.distance_fade_begin+lamp.distance_fade_length,distance)
			if distance>=lamp.distance_fade_shadow and not full_shadows:
				opacity *= 1.-smoothstep(lamp.distance_fade_shadow,lamp.distance_fade_shadow+lamp.distance_fade_length,distance) if lamp.distance_fade_length>0. else 0.
		if kind: at.origin -= _origin
		out.append_array([at.basis.x.x,at.basis.x.y,at.basis.x.z,at.basis.y.x,at.basis.y.y,at.basis.y.z,at.basis.z.x,at.basis.z.y,at.basis.z.z,
			at.origin.x,at.origin.y,at.origin.z,id&0xFFFFFF,kind,opacity,c.r,c.g,c.b,reach,angle,radius,falls,
			lamp.light_specular*(2.0 if kind else 1.0),edge,lamp.light_indirect_energy])
	return out


func _source() -> Environment:
	var source := environment
	if not source and is_instance_valid(camera):
		var world := camera.get_world_3d()
		source = camera.environment if camera.environment else world.environment
		if not source:
			source = world.fallback_environment
	if not source:
		# Without a WorldEnvironment the paint camera still needs white ambient
		# light. Otherwise all albedo is multiplied by the project clear color.
		_fallback.background_mode = Environment.BG_COLOR
		_fallback.background_color = RenderingServer.get_default_clear_color()
		source = _fallback
	return source


func _sky() -> void:
	var source := _source()
	var parts := [source.get_instance_id(),source.background_mode,source.background_color,source.background_energy_multiplier,source.ambient_light_source,
		source.ambient_light_color,source.ambient_light_energy,source.ambient_light_sky_contribution,source.sky_rotation]
	if source.sky and source.sky.sky_material:
		var paint := source.sky.sky_material
		parts.append(paint.get_instance_id())
		for item in paint.get_property_list():
			if item.usage & PROPERTY_USAGE_STORAGE and item.name!="script":
				parts.append(paint.get(item.name))
	var key := hash(parts)
	if key==_sky_key:
		return
	_sky_key = key
	for name_of in ["background_mode","background_color","background_energy_multiplier","sky","sky_rotation","sky_custom_fov"]:
		_sky_room.set(name_of,source.get(name_of))
	# White light from everywhere and no lamps: a surface shows its own color, and the sky is there too.
	_sky_room.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	_sky_room.ambient_light_color = Color.WHITE
	_sky_room.ambient_light_energy = 1
	_sky_room.ambient_light_sky_contribution = 0
	_sky_room.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	_sky_wait = SKY_WARMUP


func _bake_sky() -> void:
	var source := _source()
	var image: Image
	var mode := source.ambient_light_source
	var from_sky := mode==Environment.AMBIENT_SOURCE_SKY or (mode==Environment.AMBIENT_SOURCE_BG and source.background_mode==Environment.BG_SKY)
	var ambient := source.ambient_light_color.srgb_to_linear()*source.ambient_light_energy
	if mode==Environment.AMBIENT_SOURCE_DISABLED:
		ambient = Color.BLACK
	elif mode==Environment.AMBIENT_SOURCE_BG and not from_sky:
		ambient = source.background_color.srgb_to_linear()*source.background_energy_multiplier
	_ambient = Vector3.ZERO
	if from_sky and source.sky:
		var mix_in := source.ambient_light_sky_contribution
		image = RenderingServer.sky_bake_panorama(source.sky.get_rid(),source.background_energy_multiplier*mix_in,false,Vector2i(512,256))
		if image and not image.is_empty():
			_ambient = Vector3(ambient.r,ambient.g,ambient.b)*(1.-mix_in)
	if not image or image.is_empty():
		image = Image.create_empty(512,256,false,Image.FORMAT_RGBAF)
		image.fill(ambient)
	image.convert(Image.FORMAT_RGBAF)
	if OS.has_environment("AETHER_LOOK"):
		image.save_exr(OS.get_environment("AETHER_LOOK")+"/sky.exr")
		for y in [8,64,120,136,192,248]:
			print("AETHER sky row ",y," ",image.get_pixel(0,y)," ",image.get_pixel(128,y)," ",image.get_pixel(256,y)," ",image.get_pixel(384,y))
		print("AETHER lamps ",_now.lamps)
	# Godot's panorama has +z in its middle and is seen from outside: turn it to ours.
	image.flip_x()
	var turned := Image.create_empty(512,256,false,Image.FORMAT_RGBAF)
	turned.blit_rect(image,Rect2i(256,0,256,256),Vector2i.ZERO)
	turned.blit_rect(image,Rect2i(0,0,256,256),Vector2i(256,0))
	turned.convert(Image.FORMAT_RGBAH)
	_light.sky(turned.get_data())


# ---- each picture

# The game may choose its own smoothing while Aether is on: it comes back with Godot's light.
func _keep_sharp() -> void:
	var view := get_viewport()
	if view.use_taa or view.msaa_3d!=Viewport.MSAA_2X or view.screen_space_aa!=Viewport.SCREEN_SPACE_AA_DISABLED:
		if _frames>0:
			_smooth = [view.use_taa,view.msaa_3d if view.msaa_3d!=Viewport.MSAA_2X else _smooth[1],view.screen_space_aa]
		view.use_taa = false
		view.msaa_3d = Viewport.MSAA_2X  # for markers and labels, drawn over the picture
		view.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED


func _process(delta: float) -> void:
	if not on or not is_instance_valid(camera):
		return
	_keep_sharp()
	if not _resize():
		push_warning("Aether: "+problem)
		end()
		return
	# Reading a mesh back has Godot wait for its queue: before that queue waits for our light.
	var mark := Time.get_ticks_usec() if measure_host else 0
	_track_geometry()
	if measure_host: _interval("batches", mark)
	_drain(3000)
	if measure_host: mark = _interval("edits", mark)
	# Light what was painted in the picture before, and show that now.
	# The first taps of a newly created sky can contain black instead
	# of the background. Paint them, but wait for the first sky bake
	# before lighting a frame or seeding the temporal history. Bound
	# this to startup so an animated sky never delays a subsequent cut.
	var warming := _frames < SKY_WARMUP and _sky_wait>0 and _sky_room.background_mode==Environment.BG_SKY and _sky_room.sky!=null
	if _discard_input or warming:
		# A tap can still finish between the cut and this update. Do not
		# submit it. Only _paint below will use the replacement scene.
		arrived = false
		got_glow = false
		_discard_input = false
	elif arrived:
		arrived = false
		if _light.light(next,_now.view,_now.lamps):
			_paper.set_shader_parameter("lit",_lit[next])
			_paper.set_shader_parameter("depth",_depths[next])
			_paper.set_shader_parameter("sample_shift",_now.shift)
			_quad.show()
			_pending_holds = 0
			_hard_cut = false
			_show(_now)
			next = 1-next
			_cut = false
		else:
			problem = _light.problem()
			push_warning("Aether: "+problem)
			end()
			return
	if measure_host: mark = _interval("submit", mark)
	_sample_origin()
	_follow()
	if measure_host: mark = _interval("follow", mark)
	if _frames%8==0 or _sky_key==0:
		_sky()
	if _sky_wait>0:
		_sky_wait -= 1
		if _sky_wait==0:
			_bake_sky()
	_frames += 1
	var index := _frames%4096+1
	_paint(delta,_light.sample_offset(index))
	if measure_host: _interval("paint", mark)


func _show(view: Dictionary) -> void:
	var viewport := get_viewport().get_viewport_rid()
	# A custom light() runs on Godot's regular light path, depth-tested against Aether.
	var mask := EVERYTHING & ~LIT & ~EMIT & ~_receivers
	if _native.is_empty():
		mask &= ~LAMPS
	if not _grids.is_empty():
		mask &= ~1
	RenderingServer.camera_set_cull_mask(_show_eye,mask)
	if view.ortho:
		RenderingServer.camera_set_orthogonal(_show_eye,view.size,view.near,view.far)
	else:
		RenderingServer.camera_set_perspective(_show_eye,view.fov,view.near,view.far)
	RenderingServer.camera_set_transform(_show_eye,view.at)
	RenderingServer.camera_set_use_vertical_aspect(_show_eye,view.wide)
	RenderingServer.camera_set_camera_attributes(_show_eye,camera.attributes.get_rid() if camera.attributes else RID())
	RenderingServer.camera_set_environment(_show_eye,camera.environment.get_rid() if camera.environment else RID())
	RenderingServer.viewport_attach_camera(viewport,_show_eye)


# The picture of what glows costs more than a millisecond at 720p on an M4 even when it stays black.
func _glow_in_view() -> bool:
	var frustum: Array[Plane] = []
	for id: int in _emitters:
		var node := instance_from_id(id) as GeometryInstance3D
		if not node or not node.is_visible_in_tree():
			continue
		# A skeleton can carry a mesh out of its own box.
		if node is MeshInstance3D and node.skin:
			return true
		if frustum.is_empty():
			frustum = camera.get_frustum()
		var box := node.custom_aabb if node.custom_aabb.has_volume() else node.get_aabb()
		box = node.global_transform*box.grow(node.extra_cull_margin)
		var outside := false
		for plane in frustum:
			if plane.distance_to(box.get_support(-plane.normal))>.05:
				outside = true
				break
		if not outside:
			return true
	return false


func _paint(delta: float, jitter: Vector2) -> void:
	var at := camera.get_camera_transform()
	var ortho := camera.projection==Camera3D.PROJECTION_ORTHOGONAL
	# The game specifies the field of view on its own viewport. Godot
	# builds the paint camera's frustum on the actual integer texture.
	var aspect := float(drawn.x)/drawn.y
	var wide := camera.keep_aspect==Camera3D.KEEP_WIDTH
	# Half the height at a distance of 1, or of all of it.
	var half := camera.size*.5 if ortho else tan(deg_to_rad(camera.fov*.5))
	if wide:
		half /= float(_size.x)/_size.y
	var pixel := Vector2.ONE*(half*2/drawn.y)
	_eye.global_transform = at
	if ortho:
		_eye.set_orthogonal(half*2,camera.near,camera.far)
		_eye.global_transform = at.translated_local(Vector3(jitter.x*pixel.x,-jitter.y*pixel.y,0))
	else:
		_eye.set_frustum(half*2*camera.near,Vector2(jitter.x*pixel.x,-jitter.y*pixel.y)*camera.near,camera.near,camera.far)
	var lit := _projected_light!=0 or _glow_in_view()
	_dark.render_target_update_mode = SubViewport.UPDATE_ALWAYS if lit else SubViewport.UPDATE_DISABLED
	if lit:
		_dark_eye.global_transform = _eye.global_transform
		if ortho:
			_dark_eye.set_orthogonal(_eye.size,_eye.near,_eye.far)
		else:
			_dark_eye.set_frustum(_eye.size,_eye.frustum_offset,_eye.near,_eye.far)
	lens = PackedFloat32Array([half*aspect,half,camera.near,camera.far,jitter.x,jitter.y,1.0 if ortho else 0.0,0,
		_ambient.x,_ambient.y,_ambient.z,0])
	var b := at.basis.orthonormalized()
	var eye := at.origin - _origin
	var view := PackedFloat32Array([b.x.x,b.x.y,b.x.z,b.y.x,b.y.y,b.y.z,b.z.x,b.z.y,b.z.z,eye.x,eye.y,eye.z,
		-half*2 if ortho else rad_to_deg(atan(half))*2,camera.near,camera.far,delta,jitter.x,jitter.y,0.0 if animated_materials or _moving_projection else 1.0,2.0 if _new_world else 1.0 if _cut or _jumped else 0.0])
	_moving_projection = false
	_new_world = false
	_jumped = false
	_now = {"view":view,"shift":jitter,"lamps":_lamp_rows(),"at":at,"ortho":ortho,"fov":camera.fov,"size":camera.size,"near":camera.near,"far":camera.far,"wide":wide}


# For whoever looks for a fault: what was painted last, and the light on it, as raw files.
func save(folder: String) -> void:
	var rd := RenderingServer.get_rendering_device()
	var names := ["color","depth","normal","motion","lit"]
	for i in 5:
		var id: RID = painted[1-next][i] if i<4 else _lit[1-next].texture_rd_rid
		var file := FileAccess.open(folder.path_join(names[i]+".raw"),FileAccess.WRITE)
		file.store_buffer(rd.texture_get_data(id,0))


func gpu_times() -> PackedFloat64Array:
	return _light.times() if _light else PackedFloat64Array()


func _interval(stage: String, since: int) -> int:
	var now := Time.get_ticks_usec()
	_spent[stage] = (now-since)*.001
	return now


# Milliseconds on the main thread in the most recent frame. Read after
# frame_post_draw. "submit" includes queue back-pressure and native encoding.
# Edits include batch tracking and decal projection by default. Ask for
# exclusive stages to add the columns without counting either one twice.
func host_times(exclusive: bool = false) -> Dictionary:
	if not measure_host: return {}
	var times := _spent.duplicate()
	if exclusive and times.has("edits"):
		times.edits = maxf(0.,times.edits-times.get("batches",0.)-times.get("projections",0.))
	return times


func image_status() -> Dictionary:
	return _light.image_status() if _light else {}


# Style is independent of image scale and ray quality. Colours are linear
# multipliers, never display-space RGB. An omitted reflection_detail means
# local highlights at reduced resolution, selective reflections at native.
static func style_defaults(full_resolution: bool = false) -> Dictionary:
	return {
		"shadow_color":Color(.64,.78,1.11), "shadow_strength":.65,
		"bands":3, "bounce_saturation":1.18, "bounce_strength":1.,
		"highlight_softness":.68, "haze_color":Color(.65,.78,1.),
		"haze":.18, "reflection_detail":.46 if full_resolution else 0.,
		"spill":1.
	}


func get_style() -> String:
	return _style


func style_parameters() -> Dictionary:
	var config := style_defaults(scale>=.999)
	config.merge(_tuning,true)
	return config


static func valid_style(name_of_style: String, options: Dictionary = {}) -> bool:
	if name_of_style!="Realistic" and name_of_style!="Stylized":
		return false
	var limits := {"shadow_strength":1., "bounce_saturation":2., "bounce_strength":2.,
		"highlight_softness":1., "haze":1., "reflection_detail":1., "spill":3., "bands":8.}
	for key in options:
		var value: Variant = options[key]
		if key=="shadow_color" or key=="haze_color":
			if not value is Color:
				return false
			for channel in 3:
				if not (value[channel]>=0. and value[channel]<=2.):
					return false
		elif not limits.has(key) or not (value is float or value is int) or not (value>=0 and value<=limits[key]):
			return false
		elif key=="bands" and (value<2 or int(value)!=value):
			return false
	return true


# Replace all overrides together. A bad edit leaves the previous look intact,
# even if the view has not started yet. Use style_parameters for editing.
func set_style(name_of_style: String, options: Dictionary = {}) -> bool:
	if not valid_style(name_of_style,options):
		return false
	if name_of_style==_style and options==_tuning:
		return true
	var previous := _style
	var previous_values := _tuning
	_style = name_of_style
	_tuning = options.duplicate()
	if _light and not _submit_style():
		_style = previous
		_tuning = previous_values
		return false
	return true


func _submit_style() -> bool:
	if not _light.has_method("set_stylized"):
		return _style=="Realistic"
	if _style=="Realistic":
		return _light.set_stylized(PackedFloat32Array())
	var s := style_parameters()
	var shade: Color = s.shadow_color
	var mist: Color = s.haze_color
	return _light.set_stylized(PackedFloat32Array([shade.r,shade.g,shade.b,s.shadow_strength,
		s.bands,s.bounce_saturation,s.bounce_strength,s.highlight_softness,
		mist.r,mist.g,mist.b,s.haze,s.reflection_detail,s.spill]))


# Keep the geometry and its GPU buffers when changing quality. Recreate the shared
# images at the next frame boundary, before submitting another pair to Metal.
func set_quality(bounce: bool, fraction: float) -> void:
	if radiance==bounce and is_equal_approx(scale,fraction):
		return
	radiance = bounce
	scale = fraction
	_size = Vector2i.ZERO


# The main viewport normally shows the previous frame. During startup and
# resize the game camera is visible until the first lit picture is ready.
func has_picture() -> bool:
	return on and is_instance_valid(_quad) and _quad.visible


# Optional, for a transition where it is still safe to show the last
# presented frame. Call in frame_pre_draw while !has_picture(). Pause only
# the destination Window. The always-updating paint viewports still see the
# whole scene, including a model that must never use native lighting.
# False means no hold was taken. The caller may need to hide that model.
func hold_window(limit: int = 4) -> bool:
	if not on or _hard_cut or has_picture() or not is_inside_tree():
		return false
	if _held_window.is_valid():
		return true
	var window := get_viewport() as Window
	if not window or _pending_holds >= limit:
		return false
	var screen := window.get_viewport_rid()
	var mode := RenderingServer.viewport_get_update_mode(screen)
	if mode == RenderingServer.VIEWPORT_UPDATE_DISABLED:
		return true  # Owned by the host. Never enable it on our own.
	_pending_holds += 1
	_held_window = screen
	_window_mode = mode
	RenderingServer.viewport_set_update_mode(screen,RenderingServer.VIEWPORT_UPDATE_DISABLED)
	if not RenderingServer.frame_post_draw.is_connected(_resume_window):
		RenderingServer.frame_post_draw.connect(_resume_window,CONNECT_ONE_SHOT)
	return true


func _resume_window() -> void:
	if not _held_window.is_valid():
		return
	if RenderingServer.viewport_get_update_mode(_held_window) == RenderingServer.VIEWPORT_UPDATE_DISABLED:
		RenderingServer.viewport_set_update_mode(_held_window,_window_mode)
	_held_window = RID()


func _hide_picture() -> void:
	arrived = false
	_discard_input = true
	_quad.hide()
	if is_instance_valid(camera) and camera.is_inside_tree():
		RenderingServer.viewport_attach_camera(get_viewport().get_viewport_rid(),camera.get_camera_rid())


# For a hard cut that cannot show the old content even for one frame. The
# normal restart keeps presenting the last image while the next is prepared.
func discard_picture() -> void:
	if on:
		_resume_window()
		_hard_cut = true
		_hide_picture()
		restart()


# Another place, with light of its own. Discard all lighting history.
func restart() -> void:
	_cut = true
	_new_world = true
	_sky_key = 0


# The camera stands somewhere else in the same place: the picture starts afresh, the light in the scene stays known.
func jump() -> void:
	_jumped = true


# The same for a material whose shader the game itself changes now and then: always the last one comes back.
func lend(material: ShaderMaterial, shader: Shader) -> void:
	_before[material] = material.shader
	material.shader = shader


# Another shader for a material while Aether is on, such as water that writes its depth.
func exchange(material: ShaderMaterial, shader: Shader) -> void:
	if not _before.has(material):
		_before[material] = material.shader
		material.shader = shader
