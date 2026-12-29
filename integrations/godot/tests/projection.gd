extends "res://geometry.gd"
# A side wall near the edge of the lens. The real shadow of the rail
# must survive, but the wall must never put itself in shadow.
func test():
	out = "res://.lab/projection"
	if root.current_screen != 1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_perspective(78.,.05,200.)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color.BLACK
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	world.environment = env
	scene.add_child(world)
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(-8,0,0),Vector3.ZERO)
	sun.light_energy = .48
	sun.shadow_enabled = true
	sun.light_angular_distance = .0
	var wall := BoxMesh.new()
	wall.size = Vector3(.24,9.,10.)
	wall.material = material(Color("ded4c1"))
	body(wall,Vector3(14.12,0,-12),scene)
	var rail := BoxMesh.new()
	rail.size = Vector3(.17,.98,5.)
	rail.material = material(Color("225964"))
	body(rail,Vector3(7.,1.18,-12.),scene)
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	check(root.size == Vector2i(1280,720),"1280 by 720 window")
	var reference: float
	for ratio: float in [1.,2./3.]:
		view.scale = ratio
		if not view.begin(camera):
			print(view.problem)
			quit(2)
			return
		await frames(18)
		check(view.drawn == (Vector2i(1280,720) if ratio == 1. else Vector2i(853,480)),"actual internal size")
		var low := 1.
		var high := .0
		var first := 0.
		var peak := .0
		for n in 24:
			await process_frame
			camera.position.z = .21*sin(.15*n)
			await RenderingServer.frame_post_draw
			var image := root.get_texture().get_image()
			var lit := sample(image,Vector3(14.,-1.1,-12.)).get_luminance()
			var dark := sample(image,Vector3(14.,1.18,-12.)).get_luminance()
			low = minf(low,lit)
			high = maxf(high,dark)
			if n > 0: peak = maxf(peak,absf(lit-first))
			first = lit
			if n == 8: check(image.save_png(out+"/wall-"+str(view.drawn.x)+".png") == OK,"picture")
		print("Wall ",view.drawn," / ",root.size," minimum lit ",low," maximum shadow ",high," largest step ",peak)
		check(low > .45 and high < .18 and peak < .06,"lit wall and cast shadow at "+str(view.drawn))
		if ratio == 1.:
			reference = low
		else:
			check(absf(reference-low) < .01,"scaled wall agrees with native")
		check(not root.has_focus() and root.current_screen == 1,"display")
		view.end()
		await frames(5)
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Projection checks ",failures)
	quit(0 if failures.is_empty() else 1)
