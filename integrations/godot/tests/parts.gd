extends "res://geometry.gd"
# A rigid mesh with multiple materials shares a BLAS. Check the *shadow* of
# each part independently when a sibling is removed or exchanges its mesh.
func pair()->ArrayMesh:
	var mesh := ArrayMesh.new()
	for i in 2:
		var box := BoxMesh.new()
		box.size = Vector3(.75,.32,1.21)
		var data := box.get_mesh_arrays()
		var points: PackedVector3Array = data[Mesh.ARRAY_VERTEX]
		for k in points.size():points[k].x += (i-.5)*1.15
		data[Mesh.ARRAY_VERTEX] = points
		if i==0:
			var colors := PackedColorArray()
			colors.resize(points.size())
			colors.fill(Color("ffeecc"))
			data[Mesh.ARRAY_COLOR] = colors
		else:
			data[Mesh.ARRAY_TEX_UV] = null
			data[Mesh.ARRAY_TANGENT] = null
		mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES,data)
		var mat := material(Color("ad2a19") if i==0 else Color("317dbd"))
		mat.vertex_color_use_as_albedo = i==0
		mesh.surface_set_material(i,mat)
	return mesh

func test():
	out = "res://.lab/parts"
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
	var mesh := pair()
	var left := Vector3(-2.5,1.7,1)
	var a := body(mesh,left,scene)
	var b := body(mesh,Vector3(2.5,1.7,1),scene)
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	var first := await photo("first")
	var z := Vector3(0,0,-.7)
	var step := Vector3.RIGHT*.575
	var lit := sample(first,z).get_luminance()
	for item in [a,b]:
		check(view._nodes[item.get_instance_id()].get("grouped",false),"shared rigid mesh")
		var c := sample(first,item.position-step)
		var d := sample(first,item.position+step)
		check(c.r>c.b+.2 and d.b>d.r+.2,"separate paint")
		for k in [-1.,1.]:
			var p: Vector3 = z+Vector3.RIGHT*item.position.x+step*k
			check(sample(first,p).get_luminance()<lit-.25,"both parts occlude")
	a.queue_free()
	b.position = left
	b.set_surface_override_material(1,material(Color("27ae34")))
	view.refresh(b)
	var second := await photo("exchange")
	var changed := sample(second,left+step)
	check(changed.g>changed.b+.2,"independent material override")
	for k in [-1.,1.]:
		check(sample(second,z-Vector3.RIGHT*2.5+step*k).get_luminance()<lit-.25,"moved shadow")
		check(sample(second,z+Vector3.RIGHT*2.5+step*k).get_luminance()>lit-.08,"retired shadow")
	b.hide()
	var third := await photo("hidden")
	check(sample(third,z-Vector3.RIGHT*2.5+step).get_luminance()>lit-.08,"both parts retire")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Parts checks ",failures)
	quit(0 if failures.is_empty() else 1)
