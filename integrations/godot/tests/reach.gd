extends "res://geometry.gd"
# Interleave 244 unreachable lamps with 11 visible ones. The tile pass
# should show the exact same pools, including a bulb in the highest bit
# of the last word and a frame whose outer tiles are only partly filled.
func test():
	out = "res://.lab/reach"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.current = true
	camera.look_at_from_position(Vector3(0,6,4),Vector3.ZERO)
	camera.set_orthogonal(8.2,.05,100.)
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color("121212")
	world.environment = env
	scene.add_child(world)
	scene.add_child(sun)
	sun.light_energy = .07
	sun.shadow_enabled = false
	sun.look_at_from_position(Vector3(5,7,0),Vector3.ZERO)
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(14,10)
	floor_mesh.material = material(Color("f1ecdf"))
	body(floor_mesh,Vector3.ZERO,scene)
	var far: Array[Light3D] = []
	var active := [1,11,32,63,64,85,115,127,156,227,255]
	var centers: Array[Vector3] = []
	for k in range(1,256):
		var i := active.find(k)
		var lamp := OmniLight3D.new()
		scene.add_child(lamp)
		lamp.omni_range = 1.42
		lamp.light_energy = .65
		lamp.shadow_enabled = false
		if i<0:
			lamp.position = Vector3(140,k*.05,105)
			lamp.visible = false
			far.append(lamp)
		else:
			var center := Vector3((i%4-1.5)*1.98,0,(floori(i/4.)-1)*1.83)
			centers.append(center)
			lamp.position = center+Vector3.UP*.69
			lamp.light_color = Color.from_hsv(float(i)/11.,.76,1.)
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	for mode in ["ortho","perspective"]:
		if mode=="perspective":
			camera.set_perspective(64.,.05,100.)
			view.set_quality(false,2./3.)
		for lamp in far:lamp.visible = false
		sun.visible = false
		view.jump()
		var few := await photo(mode+"_few")
		check(view._lamp_rows().size()==11*25,mode+" reference uses untiled path")
		for lamp in far:lamp.visible = true
		view.jump()
		var many := await photo(mode+"_many")
		check(view._lamp_rows().size()==255*25,mode+" eight words")
		for i in centers.size():
			var a := sample(few,centers[i])
			var b := sample(many,centers[i])
			check(a.get_luminance()>.2 and absf(a.r-b.r)+absf(a.g-b.g)+absf(a.b-b.b)<.055,mode+" pool "+str(i))
		sun.visible = true
		view.jump()
		var all := await photo(mode+"_all")
		check(view._lamp_rows().size()==256*25,mode+" maximum")
		var blank := Vector3(0,0,-.89)
		check(sample(all,blank).get_luminance()>sample(many,blank).get_luminance()+.026,mode+" directional light")
		check(sample(all,centers.back()).get_luminance()>=sample(many,centers.back()).get_luminance()-.018,mode+" last bit")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Reach checks ",failures)
	quit(0 if failures.is_empty() else 1)
