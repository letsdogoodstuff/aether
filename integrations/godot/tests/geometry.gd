extends SceneTree
# Copy to a Godot 4.8 Forward+ project with the add-on. Run with --script and
# display/window/size/no_focus=true, --audio-driver Dummy --screen 1 --resolution 960x600.
const View = preload("res://addons/aether/aether_view.gd")
var view := View.new()
var scene := Node3D.new()
var camera := Camera3D.new()
var env := Environment.new()
var failures := PackedStringArray()
var out := "res://.lab/geometry"
var sun := DirectionalLight3D.new()
var shadow := Vector3(.56,-1,-.88)

func _initialize():
	call_deferred("test")

func check(value: bool, what: String):
	if not value:
		failures.append(what)
		print("FAIL ",what)

func frames(n: int):
	for i in n:
		await RenderingServer.frame_post_draw

func photo(label: String) -> Image:
	await frames(28)
	var image := root.get_texture().get_image()
	check(image.save_png(out+"/"+label+".png")==OK,"write "+label)
	print(label," ",image.get_size()," rigs ",view._rigs.size()," batches ",view._batches.size()," native ",view._native.size()," meshes ",view._meshes.size())
	return image

func material(color: Color) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = color
	m.roughness = .84
	return m

func body(mesh: Mesh, at: Vector3, parent: Node3D) -> MeshInstance3D:
	var item := MeshInstance3D.new()
	item.mesh = mesh
	item.position = at
	parent.add_child(item)
	return item

func skinned_box() -> ArrayMesh:
	var box := BoxMesh.new()
	box.size = Vector3(.69,.69,.69)
	var arrays := box.surface_get_arrays(0)
	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	for p in arrays[Mesh.ARRAY_VERTEX]:
		bones.append_array([0,0,0,0])
		weights.append_array([1.,0.,0.,0.])
	arrays[Mesh.ARRAY_BONES] = bones
	arrays[Mesh.ARRAY_WEIGHTS] = weights
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES,arrays)
	mesh.surface_set_material(0,material(Color("e14629")))
	return mesh

func rig(mesh: Mesh, at: Vector3, offset: float) -> Skeleton3D:
	var skeleton := Skeleton3D.new()
	skeleton.add_bone("pivot")
	skeleton.position = at
	scene.add_child(skeleton)
	var item := body(mesh,Vector3.ZERO,skeleton)
	item.skeleton = NodePath("..")
	item.skin = skeleton.create_skin_from_rest_transforms()
	skeleton.set_bone_pose_position(0,Vector3.RIGHT*offset)
	return skeleton

func sample(image: Image, p: Vector3) -> Color:
	var uv := camera.unproject_position(p) * Vector2(image.get_size()) / root.get_visible_rect().size
	var c := Color(0,0,0,0)
	for y in range(-4,5):
		for x in range(-4,5):
			c += image.get_pixel(int(uv.x)+x,int(uv.y)+y)
	return c/81.

func shade(image: Image, center: Vector3) -> float:
	return sample(image,center+shadow*center.y).get_luminance()

func test():
	print("Geometry test ",RenderingServer.get_current_rendering_method()," / ",RenderingServer.get_current_rendering_driver_name(),
		" screen ",root.current_screen," focus ",root.has_focus()," no_focus ",root.unfocusable," vsync ",DisplayServer.window_get_vsync_mode())
	print("Extension ",ClassDB.class_exists("AetherLight")," API ",RenderingServer.get_video_adapter_api_version()," audio ",AudioServer.get_output_device())
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		print("Need a second display, no focus and Metal.")
		camera.free()
		sun.free()
		scene.free()
		view.free()
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.keep_aspect = Camera3D.KEEP_HEIGHT
	camera.set_orthogonal(8.6,.05,80.)
	camera.look_at_from_position(Vector3(0,11,10),Vector3.ZERO)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color("7193af")
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color("989eab")
	env.ambient_light_energy = .45
	world.environment = env
	scene.add_child(world)
	scene.add_child(sun)
	sun.look_at_from_position(-shadow*8,Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_angular_distance = .3
	sun.light_energy = 1.4
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(25,25)
	floor_mesh.material = material(Color("bebbb4"))
	var ground := body(floor_mesh,Vector3.ZERO,scene)
	var mesh := skinned_box()
	var a := rig(mesh,Vector3(-4,1.5,-.5),-.75)
	var b := rig(mesh,Vector3(-1.1,1.5,-.5),.75)
	var mm_node := MultiMeshInstance3D.new()
	var mm := MultiMesh.new()
	mm.transform_format=MultiMesh.TRANSFORM_3D
	mm.use_colors=true
	mm.use_custom_data=true
	var cube := BoxMesh.new()
	cube.size=Vector3(.78,.78,.78)
	var mat := material(Color.WHITE)
	mat.vertex_color_use_as_albedo=true
	cube.material=mat
	mm.mesh=cube
	mm.instance_count=2
	mm.visible_instance_count=1
	mm.set_instance_transform(0,Transform3D(Basis.IDENTITY,Vector3(1,1.5,-.5)))
	mm.set_instance_color(0,Color("5669ec"))
	mm.set_instance_transform(1,Transform3D(Basis.IDENTITY,Vector3(2.7,1.5,-.5)))
	mm.set_instance_color(1,Color("a69b2d"))
	mm_node.multimesh=mm
	scene.add_child(mm_node)
	var grid := GridMap.new()
	var library := MeshLibrary.new()
	library.create_item(0)
	library.set_item_mesh(0,cube)
	grid.mesh_library=library
	grid.cell_size=Vector3(1.4,1.4,1.4)
	grid.position=Vector3(-5.3,.8,2.65)
	grid.set_cell_item(Vector3i.ZERO,0)
	grid.set_cell_item(Vector3i.RIGHT,0)
	scene.add_child(grid)
	var csg := CSGBox3D.new()
	csg.material=material(Color("238996"))
	csg.position=Vector3(.65,1.5,3.35)
	csg.size=Vector3(2,1,1)
	var cut := CSGBox3D.new()
	cut.operation=CSGShape3D.OPERATION_SUBTRACTION
	cut.size=Vector3(.7,3,2)
	csg.add_child(cut)
	scene.add_child(csg)
	var custom := body(cube,Vector3(4.6,1.5,-.5),scene)
	var ink := ShaderMaterial.new()
	ink.shader = Shader.new()
	ink.shader.code = """shader_type spatial;
render_mode ambient_light_disabled;
void fragment(){ ALBEDO=vec3(1.); }
void  light () { DIFFUSE_LIGHT=vec3(.01,.85,.04)*ATTENUATION; }"""
	custom.material_override=ink
	var occluder := body(cube,Vector3(4.,1.,3.35),scene)
	occluder.material_override = material(Color("56335e"))
	var hidden := body(cube,occluder.position+camera.global_basis.z*(-1.4),scene)
	hidden.material_override = ink
	await frames(5)
	check(a.get_child(0).get_skin_reference()!=null,"Godot bound the reference skeleton")
	await photo("standard")
	root.add_child(view)
	view.environment=env
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	if not view.begin(camera):
		print("Cannot start: ",view.problem)
		quit(2)
		return
	var one := await photo("one")
	a.set_bone_pose_position(0,Vector3.RIGHT*.75)
	b.set_bone_pose_position(0,Vector3.LEFT*.75)
	mm.visible_instance_count = 2
	mm.set_instance_transform(0,Transform3D(Basis.IDENTITY,Vector3(1,1.5,.65)))
	grid.set_cell_item(Vector3i.ZERO,-1)
	grid.set_cell_item(Vector3i.RIGHT*2,0)
	cut.position.x=.65
	var two := await photo("two")
	check(view._rigs.size()==2,"two independent rigs")
	check(view._batches.size()==2,"MultiMesh and GridMap")
	check(view._native.size()==2,"custom materials")
	var points := [a.position+Vector3.LEFT*.75,a.position+Vector3.RIGHT*.75,b.position+Vector3.RIGHT*.75,b.position+Vector3.LEFT*.75,
		Vector3(1,1.5,-.5),Vector3(2.7,1.5,-.5),grid.position+Vector3(.7,.7,.7),grid.position+Vector3(3.5,.7,.7),
		csg.position+Vector3(.67,0,0),csg.position]
	for i in points.size():
		var l1 := shade(one,points[i])
		var l2 := shade(two,points[i])
		print("shadow ",i," ",snappedf(l1,.001)," -> ",snappedf(l2,.001))
		check((l2-l1)*(1 if i%2==0 else -1)>.12,"shadow changed "+str(i))
	var green := sample(two,custom.position)
	check(green.g>green.r+.32 and green.g>green.b+.32,"Godot light() kept")
	var cover := sample(two,occluder.position)
	check(cover.g<cover.r,"custom light() behind opaque geometry")
	# A group that says it stays as it is is not read back in every picture.
	var batch := mm_node.get_instance_id()
	var before: PackedFloat32Array = view._batches[batch].buffer.duplicate()
	mm_node.set_meta("aether_still",true)
	mm.set_instance_transform(0,Transform3D(Basis.IDENTITY,Vector3(1,1.5,-.2)))
	await frames(3)
	check(view._batches[batch].buffer==before,"still group read once")
	view.refresh(mm_node)
	await frames(3)
	check(view._batches[batch].buffer!=before,"read again after a refresh")
	view.end()
	await frames(4)
	check(grid.is_visible_in_tree() and grid.get_child_count(true)==0 and mm_node.layers==1 and custom.layers==1,"source layers and nodes restored")
	# A reflection is a ray hit, not the screen-space image of the test object.
	# Flip the skin between two points while the node, material and camera stay fixed.
	for n in [b,mm_node,grid,csg,custom,occluder,hidden]:
		n.queue_free()
	var gloss := material(Color("191919"))
	gloss.roughness=.025
	ground.material_override=gloss
	var lit := material(Color("f12108"))
	lit.emission_enabled=true
	lit.emission=Color("ff2700")
	lit.emission_energy_multiplier=2.
	a.get_child(0).material_override=lit
	a.position=Vector3(0,1.3,0)
	camera.set_perspective(33.,.05,80.)
	camera.look_at_from_position(Vector3(0,1.9,8.),Vector3.ZERO)
	view.radiance=true
	await frames(4)
	await photo("standard_gloss")
	check(view.begin(camera),"second begin")
	view.restart()
	var right := await photo("right")
	a.set_bone_pose_position(0,Vector3.LEFT*.75)
	var left := await photo("left")
	for side in [-.75,.75]:
		var p := Vector3(side,-a.position.y,0)
		var here := sample(left if side<0 else right,p)
		var there := sample(right if side<0 else left,p)
		print("mirror ",side," ",here," vs ",there)
		check(here.r-there.r>.10 and here.r>here.g+.10,"reflection follows pose "+str(side))
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(3)
	print("Geometry checks ",failures)
	quit(0 if failures.is_empty() else 1)
