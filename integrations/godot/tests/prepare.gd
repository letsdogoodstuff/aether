extends "res://geometry.gd"
# Loading a second level into an active viewport must not leave old shadows
# or require the first frames of the walk to finish learning the geometry.
func test():
	out="res://.lab/prepare"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(8.,.05,80.)
	camera.look_at_from_position(Vector3(0,10,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current=true
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,7,7),Vector3.ZERO)
	sun.shadow_enabled=true
	sun.light_energy=1.8
	var plane:=PlaneMesh.new()
	plane.size=Vector2(24,15)
	plane.material=material(Color("cecdcc"))
	body(plane,Vector3.ZERO,scene)
	root.add_child(view)
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	check(not view.prepare_geometry(),"inactive view")
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	await frames(5)
	var baseline:=view._meshes.size()
	var building:=Node3D.new()
	# Different mesh resources, with a shared material. Only one of these
	# blocks will be visible at the receiver sampled below.
	var paint:=material(Color("a74c1e"))
	for i in 128:
		var mesh:=BoxMesh.new()
		mesh.size=Vector3(1.7,.16,.75)
		mesh.material=paint
		body(mesh,Vector3(0 if i==0 else 9+i,2.,1.),building)
	var tick:=Engine.get_process_frames()
	scene.add_child(building)
	check(view._queue.size()>=128,"queued chunk")
	check(view.prepare_geometry() and view._solid.is_empty() and view._queue.is_empty(),"submitted the whole chunk")
	check(view._meshes.size()==baseline+128,"all mesh sources registered")
	check(view.prepare_geometry() and Engine.get_process_frames()==tick,"idempotent and synchronous")
	view.restart()
	var loaded:=await photo("loaded")
	var lit:=sample(loaded,Vector3(2.4,0.,-1.))
	var shade_color:=sample(loaded,Vector3(0.,0.,-1.))
	check(lit.get_luminance()-shade_color.get_luminance()>.22,"chunk casts")
	# One queued refresh is still pending at the moment of removal.
	view.refresh(building)
	building.free()
	check(view.prepare_geometry() and view._meshes.size()==baseline,"removed chunk releases pending work")
	view.restart()
	var released:=await photo("released")
	check(sample(released,Vector3(0.,0.,-1.)).get_luminance()>lit.get_luminance()-.1,"no shadow after unloading")
	view.end()
	check(not view.prepare_geometry(),"ended view")
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Preparation checks ",failures)
	quit(0 if failures.is_empty() else 1)
