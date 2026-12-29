extends "res://parts.gd"
## Drive the follow step directly to compare its exact frame and queue order,
## then render each result. The second pass reuses the first pass's rows.

func exercise(direct: bool) -> float:
	view.native_follow = direct
	var carrier := Node3D.new()
	scene.add_child(carrier)
	var mesh := pair()
	var target := body(mesh,Vector3(0,1.7,1),carrier)
	target.set_meta("aether_static_group","pair")
	var id := target.get_instance_id()
	var changed := {id:true}
	for i in 18:
		var overlay := body(mesh,Vector3(25+i,0,0),carrier)
		overlay.set_meta("aether","over")
		changed[overlay.get_instance_id()] = true
	check(view.prepare_geometry(),"register fixtures")
	var known: Dictionary = view._nodes[id]
	var order := view._nodes.keys()
	var slot := order.find(id)
	view._turn = 16 - slot%16
	check(known.rows.size()==2 and known.has("region"),"two static rows")
	if direct and view._can_filter:
		check(not view._follow_candidates().has(slot),"skip an unchanged object between material samples")
	target.basis = Basis(Vector3.UP,.36).scaled(Vector3(1.04,.9,1.11))
	view._follow()
	check(known.at==target.global_transform and not known.has("region"),"basis-only change detaches a static member")
	carrier.hide()
	view._follow()
	check(not known.shown,"ancestor visibility")
	target.basis = Basis.IDENTITY
	carrier.position.x = .25
	view._follow()
	check(known.at==target.global_transform and not known.shown,"hidden movement")
	carrier.show()
	carrier.position.x = 0.
	target.visibility_range_end = 4.
	view._follow()
	check(not known.shown,"live distance limit")
	target.visibility_range_end = 0.
	view._follow()
	check(known.shown,"return to unlimited range")

	# Every slot, including non-ray nodes, must keep its one-based phase.
	var replacement := material(Color("a36220"))
	for key: int in changed:
		var item := instance_from_id(key) as MeshInstance3D
		item.material_override = replacement
	for step in 16:
		var expected: Array[int] = []
		for i in order.size():
			if changed.has(order[i]) and (i+1+view._turn+1)%16==0:
				expected.append(order[i])
		if id in expected:
			target.position.x = -.75
		view._follow()
		check(view._queue==expected,"material cadence and insertion order")
		if id in expected:
			check(known.at!=target.global_transform,"defer a move on material mismatch")
		check(view.prepare_geometry(),"refresh exactly the queued owners")
	check(known.at==target.global_transform,"replacement pose")
	var shot := await photo("filtered" if direct else "reference")
	var level := shade(shot,target.position+Vector3.RIGHT*.575)
	check(sample(shot,Vector3(2,0,-.5)).get_luminance()>level+.18,"new position shades the receiver")
	carrier.free()
	check(not view._nodes.has(id),"retire old owner")
	return level


func test():
	out = "res://.lab/follow"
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
	sun.look_at_from_position(-shadow*8,Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 1.8
	var plane := PlaneMesh.new()
	plane.size = Vector2(21,13)
	plane.material = material(Color("cecdcc"))
	body(plane,Vector3.ZERO,scene)
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	print("Native follow filter ",view._can_filter)
	if OS.get_environment("AETHER_REQUIRE_NATIVE_FOLLOW")=="1":
		check(view._can_filter,"GeometryInstance3D bindings built")
	var reference := await exercise(false)
	var filtered := await exercise(true)
	check(absf(reference-filtered)<.04,"filtered and reference shadows agree")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Follow checks ",failures)
	quit(0 if failures.is_empty() else 1)
