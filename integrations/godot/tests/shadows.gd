extends "res://geometry.gd"
# Measure noise along a wide penumbra, while also checking that its dark core,
# a razor-thin painted line and the clear lit receiver have survived.
func stats(a: Image, b: Image, label: String):
	var edge := camera.unproject_position(Vector3(-2.55,0,0))
	var steps := 0
	var changes := 0.
	var spatial := 0.
	for y in range(int(edge.y)-59,int(edge.y)+59):
		for x in range(int(edge.x)-18,int(edge.x)+18):
			var v := a.get_pixel(x,y).get_luminance()
			var around := (a.get_pixel(x,y-1).get_luminance()+a.get_pixel(x,y+1).get_luminance())*.5
			spatial += absf(v-around)
			changes += absf(v-b.get_pixel(x,y).get_luminance())
			steps += 1
	changes /= steps
	spatial /= steps
	var dark := sample(a,Vector3(-1.6,0,0)).get_luminance()
	var lit := sample(a,Vector3(-3.72,0,0)).get_luminance()
	var line := camera.unproject_position(Vector3(-3.4,0,0))
	var thin := a.get_pixel(roundi(line.x),roundi(line.y)).get_luminance()
	print(label," edge temporal ",changes," spatial ",spatial," dark ",dark," lit ",lit," paint ",thin)
	check(lit > dark+.27 and lit > thin+.28,label+" strong contrast on both sides and at painted line")
	check(changes < .039 and spatial < .028,label+" clean penumbra")

func test():
	out = "res://.lab/shadows"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(5.8,.05,80.)
	camera.look_at_from_position(Vector3(0,7,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current = true
	# Also exercises the default sky without a WorldEnvironment.
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(8,8,0),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_angular_distance = 2.15
	sun.light_energy = 1.4
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(16,16)
	floor_mesh.material = material(Color("d3ccc7"))
	body(floor_mesh,Vector3.ZERO,scene)
	var bar := BoxMesh.new()
	bar.size = Vector3(1.84,.16,2.6)
	bar.material = material(Color("c96b3d"))
	body(bar,Vector3(1.05,2.6,0),scene)
	var line := PlaneMesh.new()
	line.size = Vector2(.038,3)
	line.material = material(Color("0d1725"))
	body(line,Vector3(-3.4,.005,0),scene)
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	for scale in [1.,2./3.]:
		var label := "native" if scale==1. else "scaled"
		view.set_quality(false,scale)
		var a := await photo(label)
		await frames(7)
		stats(a,root.get_texture().get_image(),label)
		for k in 20:
			camera.position.z += .011
			await frames(1)
		a = root.get_texture().get_image()
		a.save_png(out+"/"+label+"_pan.png")
		camera.position.z += .011
		await frames(1)
		stats(a,root.get_texture().get_image(),label+" pan")
		camera.position.z = 0.
		view.jump()
	# Respect both explicit zeroes in Godot. A hard edge should sit on
	# the analytical projection of the top left edge of the blocker.
	sun.light_angular_distance = 0.
	var bulb := OmniLight3D.new()
	scene.add_child(bulb)
	bulb.position = Vector3(7,4,0)
	bulb.light_size = 0.
	view.set_quality(false,1.)
	var hard := await photo("hard")
	var rows := view._lamp_rows()
	check(rows.size()==50 and rows[20]==0 and rows[45]==0,"zero radii survive upload")
	var edge := camera.unproject_position(Vector3(-2.55,0,0))
	var width := 0.
	for y in range(int(edge.y)-50,int(edge.y)+50):
		for x in range(int(edge.x)-20,int(edge.x)+20):
			var c := hard.get_pixel(x,y).get_luminance()
			if c>.3 and c<.72:width += .01
	print("Hard transition ",width," px")
	check(width<2.2,"hard edge")
	sun.shadow_opacity = .5
	var dim := await photo("translucent")
	var dark := sample(hard,Vector3(-1.6,0,0)).get_luminance()
	var lit := sample(hard,Vector3(-3.72,0,0)).get_luminance()
	var middle := sample(dim,Vector3(-1.6,0,0)).get_luminance()
	check(middle>dark+.13 and middle<lit-.06,"translucent directional shadow")
	# A game may switch shadows off only to save Godot's shadow maps.
	bulb.hide()
	sun.shadow_enabled = false
	var open := sample(await photo("off"),Vector3(-1.6,0,0)).get_luminance()
	view.full_shadows = true
	var whole := sample(await photo("full"),Vector3(-1.6,0,0)).get_luminance()
	print("Shadow switched off ",open," full for rays ",whole)
	check(whole<open-.2,"full shadows whatever the lamp says")
	sun.set_meta("aether_no_shadow",true)
	check(sample(await photo("none"),Vector3(-1.6,0,0)).get_luminance()>open-.03,"except where a lamp has none")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(5)
	print("Shadow checks ",failures)
	quit(0 if failures.is_empty() else 1)
