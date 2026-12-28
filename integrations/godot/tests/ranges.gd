extends "res://geometry.gd"
# See both the drawn object and the separate shadow it projects on the floor.
# The pivot is deliberately far from the mesh, as in world-space batches.

func inspect_at(label: String, height: float, expected: bool) -> void:
	camera.position.y = height
	var shot := await photo(label)
	var floor_light := sample(shot,Vector3(2.,0,-.7)).get_luminance()
	var receiver := sample(shot,Vector3(0,0,-.7)).get_luminance()
	var object := sample(shot,Vector3(0,0,1.)).get_luminance()
	print(label," floor ",floor_light," receiver ",receiver," body ",object)
	check((floor_light-object>.2)==expected,label+" raster visibility")
	check((floor_light-receiver>.2)==expected,label+" shadow follows raster distance")

func test():
	out = "res://.lab/ranges"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(7.6,.05,80.)
	camera.look_at_from_position(Vector3(0,10,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current = true
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,7,7),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 1.8
	var plane := PlaneMesh.new()
	plane.size = Vector2(21,13)
	plane.material = material(Color("cecdcc"))
	body(plane,Vector3.ZERO,scene)
	var mesh := ArrayMesh.new()
	var box := BoxMesh.new()
	box.size = Vector3(1.15,.32,1.24)
	var arrays := box.get_mesh_arrays()
	var vertices: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
	for i in vertices.size():vertices[i].x += 35.
	arrays[Mesh.ARRAY_VERTEX] = vertices
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES,arrays)
	mesh.surface_set_material(0,material(Color("231416")))
	var block := body(mesh,Vector3(-35,1.7,1),scene)
	block.visibility_range_end = 12.
	block.visibility_range_end_margin = 1.
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	await inspect_at("near",10.,true)
	await inspect_at("departing",13.7,true)
	await inspect_at("out",16.,false)
	await inspect_at("returning",13.7,false)
	await inspect_at("in",11.,true)
	block.visibility_range_end = 0.
	block.visibility_range_begin = 11.
	block.visibility_range_begin_margin = .6
	await inspect_at("below",10.,false)
	await inspect_at("above",16.,true)
	block.hide()
	await inspect_at("hidden",16.,false)
	block.show()
	block.visibility_range_begin = 0.
	await inspect_at("unlimited",10.,true)
	block.visibility_range_end = 11.
	block.custom_aabb = AABB(Vector3(34,-2,-1),Vector3(25,4,2))
	await inspect_at("custom",10.,false)
	block.custom_aabb = AABB()
	await inspect_at("restored",10.,true)
	view.end()
	check(block.layers==1 and block.visibility_range_end==11. and block.visibility_range_end_margin==1.,"host settings intact")
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Range checks ",failures)
	quit(0 if failures.is_empty() else 1)
