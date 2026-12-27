extends Node
# Aether's light for one viewport of any Godot scene. Godot draws every surface with the materials it has, but without light, in a
# viewport of its own; the class AetherLight lights them with rays; the game's viewport shows that and draws everything see-through over it:
# markers, flames, rain, labels, menus. The game keeps its camera, its nodes and its lamps. What is shown is one picture old.
#
# A node may say how it is treated with set_meta("aether", ...): "paint" lit by Aether, "behind" painted, but as the background,
# "over" drawn by Godot on top, "off" not at all.
const LIT := 1 << 19        # the visual layer of what Aether lights
const LAMPS := 1 << 18      # and of the lamps that it does that with: Godot draws no shadow maps for them
const EVERYTHING := 0xFFFFF
const INSTANCE := 16
const COPY := """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D color;
layout(set = 0, binding = 1) uniform sampler2D depth;
layout(set = 0, binding = 2) uniform sampler2D normal;
layout(set = 0, binding = 3) uniform sampler2D motion;
layout(set = 0, binding = 4) uniform sampler2D solid;
layout(set = 0, binding = 5, rgba16f) uniform restrict writeonly image2D to_color;
layout(set = 0, binding = 6, r32f) uniform restrict writeonly image2D to_depth;
layout(set = 0, binding = 7, rgba8) uniform restrict writeonly image2D to_normal;
layout(set = 0, binding = 8, rg16f) uniform restrict writeonly image2D to_motion;
layout(push_constant) uniform Push { vec4 lens; vec4 jitter; } push;  // tangents of half the angles, near, far; z: 1 for an orthographic camera
float along(float d) { return push.jitter.z != 0.0 ? push.lens.w - d * (push.lens.w - push.lens.z) : push.lens.z * push.lens.w / (push.lens.z + d * (push.lens.w - push.lens.z)); }
vec3 place(ivec2 p, vec2 size) {
	vec2 at = (vec2(p) + 0.5 + push.jitter.xy) / size * 2.0 - 1.0;
	float z = along(texelFetch(depth, clamp(p, ivec2(0), ivec2(size) - 1), 0).r);
	return vec3(vec2(at.x, -at.y) * push.lens.xy * (push.jitter.z != 0.0 ? 1.0 : z), -z);
}
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy), size = imageSize(to_color);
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
	if (d > 0.0 && length(place(p, vec2(size))) > 0.9 * push.lens.w) d = 0.0;  // a backdrop
	imageStore(to_color, p, texelFetch(color, p, 0));
	imageStore(to_depth, p, vec4(d));
	imageStore(to_normal, p, n);
	imageStore(to_motion, p, texelFetch(motion, p, 0));
}"""
const KEEP := """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1, r32f) uniform restrict writeonly image2D solid;
void main() { imageStore(solid, ivec2(gl_GlobalInvocationID.xy), texelFetch(depth, ivec2(gl_GlobalInvocationID.xy), 0)); }"""
const SHOW := """shader_type spatial;
render_mode unshaded, shadows_disabled, cull_disabled, depth_draw_always;
uniform sampler2D lit : filter_nearest, repeat_disable;
uniform sampler2D depth : filter_nearest, repeat_disable;
void vertex() { POSITION = vec4(VERTEX.xy, 1.0, 1.0); }
void fragment() {
	float d = textureLod(depth, SCREEN_UV, 0.0).r;
	ALBEDO = textureLod(lit, SCREEN_UV, 0.0).rgb;
	DEPTH = max(d, 1e-12);
	// Godot's fog goes by where the surface is. The sky has its own.
	vec4 p = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, d, 1.0);
	LIGHT_VERTEX = d > 0.0 ? p.xyz / p.w : vec3(0.0, 0.0, -0.001);
}"""


# Copies what Godot has drawn into textures that Aether owns. `keep`: only the depth of what is solid, before anything see-through.
class Tap extends CompositorEffect:
	var keep := false
	var owner_view
	var pipe := RID()
	var shader := RID()
	var sampler := RID()
	func _init(first: bool, view) -> void:
		keep = first
		owner_view = weakref(view)
		effect_callback_type = EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT if first else EFFECT_CALLBACK_TYPE_POST_TRANSPARENT
		access_resolved_color = true
		access_resolved_depth = true
		needs_normal_roughness = true
		needs_motion_vectors = true
	func _render_callback(_type: int, data: RenderData) -> void:
		var view = owner_view.get_ref()
		if not view or not view.on or view.lens.is_empty():  # no camera yet: begun after this picture's _process
			return
		var rd := RenderingServer.get_rendering_device()
		var buffers := data.get_render_scene_buffers() as RenderSceneBuffersRD
		var size := buffers.get_internal_size()
		if size != view.drawn or not buffers.has_texture("forward_clustered","normal_roughness"):
			return
		if not pipe.is_valid():
			var source := RDShaderSource.new()
			source.source_compute = KEEP if keep else COPY
			shader = rd.shader_create_from_spirv(rd.shader_compile_spirv_from_source(source))
			pipe = rd.compute_pipeline_create(shader)
			sampler = rd.sampler_create(RDSamplerState.new())
		var from: Array[RID] = [buffers.get_depth_texture()]
		var to: Array = [view.solid]
		if not keep:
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
		if not keep:
			var push := PackedFloat32Array(view.lens)
			rd.compute_list_set_push_constant(list,push.to_byte_array(),push.size()*4)
		@warning_ignore("integer_division")
		rd.compute_list_dispatch(list,(size.x+7)/8,(size.y+7)/8,1)
		rd.compute_list_end()
		if not keep:
			view.arrived = true
	func free_all() -> void:
		var rd := RenderingServer.get_rendering_device()
		for id in [pipe,shader,sampler]:
			if id.is_valid():
				rd.free_rid(id)
		pipe = RID()
		shader = RID()
		sampler = RID()


var on := false
var problem := ""
var camera: Camera3D          # the game's own
var environment: Environment  # what lights the scene: its sky. Set by the game whenever it is another object
var radiance := true          # bounced light and reflections; false: direct light and the sky alone
var scale := 1.0              # how much of the picture's width and height is drawn
var shaders := ""             # the folder with Aether's compiled shaders
var look := Callable()        # look.call(node, surface, material) -> {} or {"colors","indices","color","texture","turn","cutoff","vertex_colors","roughness","metallic","glow","casts","skip"}
var overlays: Array[Material] = []  # passes on top of painted materials that are markers, see twin()

# For Tap, on the thread that draws.
var drawn := Vector2i.ZERO
var solid := RID()
var painted := [[],[]]
var next := 0
var lens := PackedFloat32Array()
var arrived := false

var _light: Object
var _room: SubViewport
var _eye: Camera3D           # paints
var _show_eye := RID()       # shows, as the game's camera was a picture ago
var _taps: Array[Tap] = []
var _quad: MeshInstance3D
var _paper := ShaderMaterial.new()
var _lit: Array[Texture2DRD] = []
var _depths: Array[Texture2DRD] = []
var _wraps: Array[RID] = []
var _index := 0
var _frames := 0
var _cut := true
var _new_world := false
var _jumped := false
var _solid := []
var _now := {}               # the view being painted
var _size := Vector2i.ZERO
var _nodes := {}             # instance id -> what is known of a node
var _lamps := {}
var _queue: Array[int] = []
var _meshes := {}            # mesh id and surface -> number in Aether
var _pictures := {}
var _surfaces := PackedFloat32Array()
var _surface_ids := {}
var _places := PackedFloat32Array()
var _dirty := false
var _sky_key := 0
var _sky_wait := 0
var _sky_room: Environment
var _seen := {}
var _before := {}
var _pool: Array[int] = []
var _row_mesh := {}
var _row_key := {}
var _uses := {}
var _smooth := []            # the viewport's own smoothing: Aether's picture is smooth already
var _turn := 0


static func available() -> bool:
	return ClassDB.class_exists("AetherLight") and RenderingServer.get_rendering_device()!=null and "Metal" in RenderingServer.get_video_adapter_api_version() + str(RenderingServer.get_current_rendering_driver_name())


func begin(view_camera: Camera3D) -> bool:
	camera = view_camera
	process_priority = 1000
	if on:
		return true
	if not ClassDB.class_exists("AetherLight"):
		problem = "Aether's add-on is not here"
		return false
	_light = ClassDB.instantiate("AetherLight")
	_smooth = [get_viewport().use_taa,get_viewport().msaa_3d,get_viewport().screen_space_aa]
	_make_room()
	on = true
	if not _resize():
		end()
		return false
	var clock := Time.get_ticks_msec()
	var tree := get_tree()
	tree.node_added.connect(_added)
	for node in tree.root.find_children("*","VisualInstance3D",true,false):
		_added(node)
	_drain(100000000)
	print_verbose("Aether knows the scene after ",Time.get_ticks_msec()-clock," ms: ",_nodes.size()," nodes, ",_meshes.size()," meshes, ",_lamps.size()," lamps")
	return true


func end() -> void:
	if not _light:
		return
	on = false
	if get_tree().node_added.is_connected(_added):
		get_tree().node_added.disconnect(_added)
	var view := get_viewport()
	view.use_taa = _smooth[0]
	view.msaa_3d = _smooth[1]
	view.screen_space_aa = _smooth[2]
	if is_instance_valid(camera):
		RenderingServer.viewport_attach_camera(view.get_viewport_rid(),camera.get_camera_rid())
	for id: int in _nodes:
		var node := instance_from_id(id) as VisualInstance3D
		if node:
			node.layers = _nodes[id].layers
			for twin: Node in _nodes[id].twins:
				twin.queue_free()
	for id: int in _lamps:
		var lamp := instance_from_id(id) as Light3D
		if lamp:
			lamp.layers = _lamps[id]
	for shader_material: ShaderMaterial in _before:
		shader_material.shader = _before[shader_material]
	_before.clear()
	_nodes.clear()
	_lamps.clear()
	_queue.clear()
	_meshes.clear()
	_pictures.clear()
	_surface_ids.clear()
	_surfaces.clear()
	_places.clear()
	_pool.clear()
	_row_key.clear()
	_uses.clear()
	_solid.clear()
	_sky_key = 0
	_quad.queue_free()
	_room.queue_free()
	for texture: Texture2DRD in _lit + _depths:
		texture.texture_rd_rid = RID()
	RenderingServer.free_rid(_show_eye)
	_release()
	for tap in _taps:
		tap.free_all()
	_taps.clear()
	_light.stop()
	_light = null
	_size = Vector2i.ZERO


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
	_show_eye = RenderingServer.camera_create()
	RenderingServer.camera_set_cull_mask(_show_eye,EVERYTHING & ~LIT & ~LAMPS)
	var sheet := QuadMesh.new()
	sheet.size = Vector2(2,2)
	_paper.shader = Shader.new()
	_paper.shader.code = SHOW
	_paper.render_priority = -128  # first of all: other things lie on it
	_quad = MeshInstance3D.new()
	_quad.name = "Aether's picture"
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
	painted = [[],[]]


func _resize() -> bool:
	var size := Vector2i(get_viewport().get_visible_rect().size)
	var window := get_viewport() as Window
	if window:
		size = window.size
	elif get_viewport() is SubViewport:
		size = (get_viewport() as SubViewport).size
	var key := Vector2i(size.x,size.y)
	if key==_size or size.x<16 or size.y<16:
		return true
	for texture: Texture2DRD in _lit + _depths:
		texture.texture_rd_rid = RID()
	_release()
	_quad.hide()
	arrived = false
	var rd := RenderingServer.get_rendering_device()
	var queue := rd.get_driver_resource(RenderingDevice.DRIVER_RESOURCE_COMMAND_QUEUE,RID(),0)
	if not _light.start(shaders,queue,size.x,size.y,radiance,scale):
		problem = _light.problem()
		return false
	_size = key
	drawn = _light.drawn()
	_room.size = drawn
	var kinds := [RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT,RenderingDevice.DATA_FORMAT_R32_SFLOAT,RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM,
		RenderingDevice.DATA_FORMAT_R16G16_SFLOAT,RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT]
	for set_index in 2:
		for i in 5:
			var lit := i==4
			var usage := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | (RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT if lit else RenderingDevice.TEXTURE_USAGE_STORAGE_BIT) | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
			var extent := size if lit else drawn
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
	if node is VisualInstance3D and not _room.is_ancestor_of(node):
		_queue.append(node.get_instance_id())


# Looks at a node again after its mesh, its materials or its meta "aether" changed.
func refresh(node: Node) -> void:
	for child: Node in [node] + node.find_children("*","VisualInstance3D",true,false):
		if child is VisualInstance3D:
			_queue.append(child.get_instance_id())


# Who sees a node is settled at once. What rays need of it takes longer, and follows a few at a time.
func _drain(most: int) -> void:
	while not _queue.is_empty():
		var node := instance_from_id(_queue.pop_back()) as VisualInstance3D
		if node and node.is_inside_tree() and node.get_world_3d()==_room.world_3d:
			if node is Light3D:
				if not _lamps.has(node.get_instance_id()):
					_lamps[node.get_instance_id()] = node.layers
					node.tree_exiting.connect(_gone.bind(node.get_instance_id()),CONNECT_ONE_SHOT)
				node.layers = LAMPS
			elif node is GeometryInstance3D:
				_learn(node)
	var start := Time.get_ticks_usec()
	while not _solid.is_empty() and Time.get_ticks_usec()-start < most:
		var node := instance_from_id(_solid.pop_back()) as GeometryInstance3D
		if node and node.is_inside_tree() and _nodes.has(node.get_instance_id()):
			_trace(node,_nodes[node.get_instance_id()])


func _shader_way(material: Material) -> String:
	if material is BaseMaterial3D:
		return "over" if material.shading_mode==BaseMaterial3D.SHADING_MODE_UNSHADED else "paint"
	if not material is ShaderMaterial or not material.shader:
		return "paint"
	var shader: Shader = _before.get(material,material.shader)
	var id := shader.get_instance_id()
	if not _seen.has(id):
		var code := shader.code
		var modes := ""
		for part in code.split("render_mode ").slice(1):
			modes += part.get_slice(";",0)+","
		_seen[id] = "over" if "unshaded" in modes or "depth_draw_never" in modes or "ALPHA =" in code and not "TRANSLUCENT" in code else "paint"
	return _seen[id]


func _material(node: GeometryInstance3D, mesh: Mesh, surface: int) -> Material:
	if node.material_override:
		return node.material_override
	if node is MeshInstance3D and node.get_surface_override_material(surface):
		return node.get_surface_override_material(surface)
	return mesh.surface_get_material(surface)


func _learn(node: GeometryInstance3D) -> void:
	var id := node.get_instance_id()
	var mesh: Mesh
	if node is MeshInstance3D:
		mesh = node.mesh
	elif node is MultiMeshInstance3D and node.multimesh:
		mesh = node.multimesh.mesh
	var way: String = node.get_meta("aether","")
	if way.is_empty():
		way = "over"
		if mesh:
			for i in mesh.get_surface_count():
				if _shader_way(_material(node,mesh,i))=="paint":
					way = "paint"
	var known: Dictionary = _nodes.get(id,{})
	if known.is_empty():
		known = {"layers":node.layers,"twins":[],"rows":[],"mesh":0,"at":Transform3D(),"shown":false,"looks":0}
		_nodes[id] = known
		node.tree_exiting.connect(_gone.bind(id),CONNECT_ONE_SHOT)
	node.layers = LIT if way in ["paint","behind"] else known.layers if way=="over" else 0
	_drop(known)
	for twin: Node in known.twins:
		twin.queue_free()
	known.twins.clear()
	known.mesh = mesh.get_instance_id() if mesh else 0
	known.looks = _looks(node,mesh)
	known.traced = way=="paint" and node is MeshInstance3D and mesh!=null
	if not known.traced:
		return
	_solid.append(id)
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


func _trace(node: GeometryInstance3D, known: Dictionary) -> void:
	if not known.traced or known.rows:
		return
	var mesh: Mesh = node.mesh
	if not mesh:
		return
	for i in mesh.get_surface_count():
		var material := _material(node,mesh,i)
		if node.cast_shadow==GeometryInstance3D.SHADOW_CASTING_SETTING_OFF and not node.get_meta("aether_rays",true):
			continue
		var row := _row(node,mesh,i,material)
		if row>=0:
			known.rows.append(row)
	known.at = node.global_transform
	known.shown = node.is_visible_in_tree()
	for row: int in known.rows:
		_place(row,known.at,known.shown)


func _looks(node: GeometryInstance3D, mesh: Mesh) -> int:
	if not mesh:
		return 0
	var ids := [mesh.get_instance_id()]
	for i in mesh.get_surface_count():
		var material := _material(node,mesh,i)
		ids.append(material.get_instance_id() if material else 0)
		if material and material.next_pass:
			ids.append(material.next_pass.get_instance_id())
	return hash(ids)


func _gone(id: int) -> void:
	if _nodes.has(id):
		_drop(_nodes[id])
		_nodes.erase(id)
	_lamps.erase(id)


func _drop(known: Dictionary) -> void:
	for row: int in known.rows:
		var key: String = _row_key[row]
		_uses[key] -= 1
		if _uses[key]==0:
			_light.remove_mesh(_meshes[key])
			_meshes.erase(key)
			_uses.erase(key)
		_places[row*INSTANCE+12] = 0
		_pool.append(row)
		_dirty = true
	known.rows.clear()


func _row(node: GeometryInstance3D, mesh: Mesh, surface: int, material: Material) -> int:
	var given: Dictionary = look.call(node,surface,material) if look.is_valid() else {}
	if given.get("skip",false) or (mesh is ArrayMesh and mesh.surface_get_primitive_type(surface)!=Mesh.PRIMITIVE_TRIANGLES):
		return -1
	if _clear(material):
		return -1  # rays go through
	var picture := 0
	var color := Color.WHITE
	var metallic := 0.0
	var roughness := .8
	var glow := Color.BLACK
	var texture: Texture2D
	var cutoff := 0.0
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
			glow = material.emission.srgb_to_linear()*material.emission_energy_multiplier
	color = given.get("color",color)
	metallic = given.get("metallic",metallic)
	roughness = given.get("roughness",roughness)
	glow = given.get("glow",glow)
	texture = given.get("texture",texture)
	cutoff = given.get("cutoff",cutoff)
	turn = given.get("turn",turn)
	var colors: PackedColorArray = given.get("colors",PackedColorArray())
	var some: PackedInt32Array = given.get("indices",PackedInt32Array())
	var key := "%d %d %d %d %d %.3f %s" % [mesh.get_instance_id(),surface,texture.get_instance_id() if texture else 0,hash(colors) if colors else 0,hash(some) if some else 0,cutoff,turn]
	if not _meshes.has(key):
		if texture:
			picture = _picture(texture)
		var arrays := mesh.surface_get_arrays(surface)
		if arrays.is_empty() or arrays[Mesh.ARRAY_NORMAL]==null:
			return -1
		var own: int = given.get("vertex_colors",0)  # 1: linear, 2: sRGB
		if material is BaseMaterial3D and material.vertex_color_use_as_albedo:
			own = 2 if material.vertex_color_is_srgb else 1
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
		_meshes[key] = _light.add_mesh(arrays[Mesh.ARRAY_VERTEX],arrays[Mesh.ARRAY_NORMAL],indices if indices!=null else PackedInt32Array(),
			uvs if uvs!=null else PackedVector2Array(),picture,colors,cutoff)
	if _meshes[key]==0:
		return -1
	_uses[key] = _uses.get(key,0)+1
	var values := PackedFloat32Array([color.r,color.g,color.b,metallic,clampf(roughness,.02,1),glow.r,glow.g,glow.b])
	var name_of := hash(values)
	if not _surface_ids.has(name_of):
		@warning_ignore("integer_division")
		_surface_ids[name_of] = _surfaces.size()/8
		_surfaces.append_array(values)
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
	_places[row*INSTANCE+15] = 1.0 if given.get("casts",true) else 0.0
	_row_mesh[row] = _meshes[key]
	_row_key[row] = key
	return row


func _clear(material: Material) -> bool:
	if material is BaseMaterial3D:
		return material.transparency in [BaseMaterial3D.TRANSPARENCY_ALPHA,BaseMaterial3D.TRANSPARENCY_ALPHA_DEPTH_PRE_PASS]
	return material is ShaderMaterial and material.shader and "#define TRANSLUCENT" in material.shader.code


func _picture(texture: Texture2D) -> int:
	var id := texture.get_instance_id()
	if not _pictures.has(id):
		var image := texture.get_image()
		if not image or image.is_empty():
			return 0
		image = image.duplicate()
		if image.is_compressed():
			image.decompress()
		image.clear_mipmaps()
		image.convert(Image.FORMAT_RGBA8)
		_pictures[id] = _light.add_picture(image.get_data(),image.get_width(),image.get_height())
	return _pictures[id]


func _place(row: int, at: Transform3D, shown: bool) -> void:
	var i := row*INSTANCE
	for c in 4:
		var v := at.basis[c] if c<3 else at.origin
		_places[i+c*3] = v.x
		_places[i+c*3+1] = v.y
		_places[i+c*3+2] = v.z
	_places[i+12] = _row_mesh[row] if shown else 0
	_dirty = true


# Everything is looked at each picture for where it is, and by and by for how it looks.
func _follow() -> void:
	_turn += 1
	var number := 0
	for id: int in _nodes:
		var known: Dictionary = _nodes[id]
		number += 1
		if known.rows.is_empty() and (number+_turn)%16:
			continue
		var node := instance_from_id(id) as GeometryInstance3D
		if not node:
			continue
		if (number+_turn)%16==0:
			var mesh: Mesh = node.mesh if node is MeshInstance3D else node.multimesh.mesh if node is MultiMeshInstance3D and node.multimesh else null
			if _looks(node,mesh)!=known.looks:
				_queue.append(id)
				continue
		if known.rows.is_empty():
			continue
		var at := node.global_transform
		var shown := node.is_visible_in_tree()
		if at!=known.at or shown!=known.shown:
			known.at = at
			known.shown = shown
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
		var layer: int = _lamps[id] if air and lamp is DirectionalLight3D else LAMPS
		if lamp.layers!=layer:
			lamp.layers = layer
		if not lamp.is_visible_in_tree() or lamp.light_energy<=0:
			continue
		var kind := 0
		var reach := 0.0
		var angle := 0.0
		var radius := lamp.light_size
		var falls := 2.0
		if lamp is DirectionalLight3D:
			radius = deg_to_rad(maxf(lamp.light_angular_distance,.2665))
		elif lamp is OmniLight3D:
			kind = 1
			reach = lamp.omni_range
			falls = lamp.omni_attenuation
		else:
			kind = 2
			reach = lamp.spot_range
			angle = lamp.spot_angle
			falls = lamp.spot_attenuation
		if kind and radius<=0:
			radius = .03
		var at := lamp.global_transform
		var c := lamp.light_color.srgb_to_linear()*lamp.light_energy
		out.append_array([at.basis.x.x,at.basis.x.y,at.basis.x.z,at.basis.y.x,at.basis.y.y,at.basis.y.z,at.basis.z.x,at.basis.z.y,at.basis.z.z,
			at.origin.x,at.origin.y,at.origin.z,id&0xFFFFFF,kind,1.0 if lamp.has_meta("aether_no_shadow")==false else 0.0,c.r,c.g,c.b,reach,angle,radius,falls])
	return out


func _sky() -> void:
	var source := environment
	if not source and is_instance_valid(camera):
		source = camera.environment if camera.environment else camera.get_world_3d().environment
	if not source:
		return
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
	_sky_wait = 3  # Godot draws the new sky first


func _bake_sky() -> void:
	var source := environment if environment else camera.environment if camera.environment else camera.get_world_3d().environment
	var image: Image
	if source.background_mode==Environment.BG_SKY and source.sky:
		image = RenderingServer.sky_bake_panorama(source.sky.get_rid(),source.background_energy_multiplier*source.ambient_light_energy,false,Vector2i(512,256))
	if not image or image.is_empty():
		image = Image.create_empty(512,256,false,Image.FORMAT_RGBAF)
		var c := source.ambient_light_color if source.ambient_light_source==Environment.AMBIENT_SOURCE_COLOR else source.background_color
		image.fill(c.srgb_to_linear()*source.ambient_light_energy)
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

func _radical(i: int, base: int) -> float:
	var out := 0.0
	var f := 1.0
	while i:
		f /= base
		out += f*(i%base)
		@warning_ignore("integer_division")
		i /= base
	return out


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
	_drain(3000)
	# Light what was painted in the picture before, and show that now.
	if arrived:
		arrived = false
		if _light.light(next,_now.view,_now.lamps):
			_paper.set_shader_parameter("lit",_lit[next])
			_paper.set_shader_parameter("depth",_depths[next])
			_quad.show()
			_show(_now)
			next = 1-next
			_cut = false
		else:
			problem = _light.problem()
			push_warning("Aether: "+problem)
	_follow()
	if _frames%8==0 or _sky_key==0:
		_sky()
	if _sky_wait>0:
		_sky_wait -= 1
		if _sky_wait==0:
			_bake_sky()
	if _dirty:
		_dirty = false
		_light.place(_places,_surfaces)
	_frames += 1
	var index := _frames%4096+1
	_paint(delta,Vector2(_radical(index,2)-.5,_radical(index,3)-.5))


func _show(view: Dictionary) -> void:
	var viewport := get_viewport().get_viewport_rid()
	if view.ortho:
		RenderingServer.camera_set_orthogonal(_show_eye,view.size,view.near,view.far)
	else:
		RenderingServer.camera_set_perspective(_show_eye,view.fov,view.near,view.far)
	RenderingServer.camera_set_transform(_show_eye,view.at)
	RenderingServer.camera_set_use_vertical_aspect(_show_eye,view.wide)
	RenderingServer.camera_set_camera_attributes(_show_eye,camera.attributes.get_rid() if camera.attributes else RID())
	RenderingServer.camera_set_environment(_show_eye,camera.environment.get_rid() if camera.environment else RID())
	RenderingServer.viewport_attach_camera(viewport,_show_eye)


func _paint(delta: float, jitter: Vector2) -> void:
	var at := camera.get_camera_transform()
	var ortho := camera.projection==Camera3D.PROJECTION_ORTHOGONAL
	var aspect := float(_size.x)/_size.y
	var wide := camera.keep_aspect==Camera3D.KEEP_WIDTH
	# Half the height at a distance of 1, or of all of it.
	var half := camera.size*.5 if ortho else tan(deg_to_rad(camera.fov*.5))
	if wide:
		half /= aspect
	var pixel := Vector2(half*aspect*2/drawn.x,half*2/drawn.y)
	_eye.global_transform = at
	if ortho:
		_eye.set_orthogonal(half*2,camera.near,camera.far)
		_eye.global_transform = at.translated_local(Vector3(jitter.x*pixel.x,-jitter.y*pixel.y,0))
	else:
		_eye.set_frustum(half*2*camera.near,Vector2(jitter.x*pixel.x,-jitter.y*pixel.y)*camera.near,camera.near,camera.far)
	lens = PackedFloat32Array([half*aspect,half,camera.near,camera.far,jitter.x,jitter.y,1.0 if ortho else 0.0,0])
	var b := at.basis.orthonormalized()
	var view := PackedFloat32Array([b.x.x,b.x.y,b.x.z,b.y.x,b.y.y,b.y.z,b.z.x,b.z.y,b.z.z,at.origin.x,at.origin.y,at.origin.z,
		-half*2 if ortho else rad_to_deg(atan(half))*2,camera.near,camera.far,delta,jitter.x,jitter.y,0.0,2.0 if _new_world else 1.0 if _cut or _jumped else 0.0])
	_new_world = false
	_jumped = false
	_now = {"view":view,"lamps":_lamp_rows(),"at":at,"ortho":ortho,"fov":camera.fov,"size":camera.size,"near":camera.near,"far":camera.far,"wide":wide}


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


# Another place, with light of its own: nothing of the one before is left.
func restart() -> void:
	_cut = true
	_new_world = true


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
