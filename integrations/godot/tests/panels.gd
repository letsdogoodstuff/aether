extends "res://geometry.gd"
# The green plates sit just in front of and behind a painted wall.
# Both depth tests must be stable under subpixel jitter while panning.
func test():
	out = "res://.lab/panels"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_perspective(64.,.05,100.)
	camera.position = Vector3(0,0,4)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color.BLACK
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	world.environment = env
	scene.add_child(world)
	sun.free()
	var panel := QuadMesh.new()
	panel.size = Vector2(3.5,2.6)
	var red := material(Color("721c10"))
	red.emission_enabled = true
	red.emission = Color("bd1c14")
	panel.material = red
	var wall := body(panel,Vector3.ZERO,scene)
	var green := material(Color("14eb2a"))
	green.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	var plate := QuadMesh.new()
	plate.size = Vector2(.86,.93)
	plate.material = green
	var plates: Array[MeshInstance3D] = []
	for k in 2:
		var surface := body(plate,Vector3.ZERO,scene)
		surface.set_meta("aether","over")
		plates.append(surface)
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	# Clearance still has to cover the two MSAA sample positions in a
	# native pixel. The second, steeper wall needs a wider gap.
	for trial in 4:
		var steep := trial>=2
		var tilt := Basis(Vector3.UP,.81 if steep else .49)*Basis(Vector3.RIGHT,.34 if steep else .075)
		var gap := .004 if steep else .002
		wall.basis = tilt
		for k in 2:
			var side := 1. if k==0 else -1.
			plates[k].transform = Transform3D(tilt,tilt*Vector3(-side*.56,0,side*gap))
		var scale_by := 1. if trial%2==0 else 2./3.
		view.scale = scale_by
		if not view.begin(camera):
			print(view.problem)
			quit(2)
			return
		await frames(15)
		var misses := [0,0]
		var logged := [false,false]
		for n in 32:
			await process_frame
			camera.position.x = .18*sin(.18*n)
			await RenderingServer.frame_post_draw
			var image := root.get_texture().get_image()
			for k in 2:
				var p := Vector2i(camera.unproject_position(plates[k].position))
				var bad := 0
				for j in range(-18,19,3):
					for i in range(-14,15,2):
						var c := image.get_pixelv(p+Vector2i(i,j))
						if not (c.g>c.r+.35 if k==0 else c.r>c.g+.24): bad+=1
				misses[k] += bad
				if (bad>0 and not logged[k]) or (n==31 and k==0):
					check(image.save_png(out+"/%d-%d-%d.png"%[trial,k,n])==OK,"image")
					logged[k] = true
		print("Native panels ",view.drawn," / ",root.size," lost in front, seen from behind ",misses,", gap ",gap)
		check(misses==[0,0],"plate depth at "+str(view.drawn)+" gap "+str(gap))
		check(not root.has_focus() and root.current_screen==1,"display")
		view.end()
		await frames(5)
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Panel checks ",failures)
	quit(0 if failures.is_empty() else 1)
