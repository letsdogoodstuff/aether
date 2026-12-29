extends "res://geometry.gd"
# A lit casting, a polished bead and a luminous panel. Neither the view nor
# the scene is replaced between styles, including after a resize and restart.
func difference(a: Image, b: Image) -> float:
	var total := 0.
	var n := 0
	for y in range(32,a.get_height()-32,7):
		for x in range(32,a.get_width()-32,7):
			var d := a.get_pixel(x,y)-b.get_pixel(x,y)
			total += (absf(d.r)+absf(d.g)+absf(d.b))/3.
			n += 1
	return total/n

func test():
	out = "res://.lab/stylized"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_perspective(52.,.05,90.)
	camera.look_at_from_position(Vector3(1.6,2.7,5.7),Vector3(0,.74,0))
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color("789cc5")
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color("add0ea")
	env.ambient_light_energy = .72
	world.environment = env
	scene.add_child(world)
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(-3,4,-2),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 1.8
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(15,15)
	floor_mesh.material = material(Color("c1b8a3"))
	body(floor_mesh,Vector3.ZERO,scene)
	var bead := SphereMesh.new()
	bead.radius = .93
	bead.height = 1.86
	var polish := material(Color("658383"))
	polish.metallic = .58
	polish.roughness = .11
	bead.material = polish
	body(bead,Vector3(-.91,.93,0.),scene)
	var figure := ShaderMaterial.new()
	figure.shader = preload("res://addons/aether/aether_figure.gdshader")
	var unset := View.figure_look(figure)
	check(unset.color==Color.WHITE and unset.cutoff<0. and not unset.glow_lights and unset.vertex_colors==0,"default character proxy")
	figure.set_shader_parameter("pigment",Color("92afdd"))
	figure.set_shader_parameter("region",3)
	figure.set_shader_parameter("vertex_mode",1)
	var proxy := View.figure_look(figure)
	check(view._emits(figure) and is_equal_approx(proxy.roughness,.58) and proxy.vertex_colors==1,"figure rays and visible ink")
	figure.set_shader_parameter("cutoff",.33)
	check(is_equal_approx(View.figure_look(figure).cutoff,.33),"preserve an authored alpha test")
	figure.set_shader_parameter("cutoff",0.)
	check(View.figure_look(figure).cutoff<0.,"zero restores opaque rays")
	var trim := SphereMesh.new()
	trim.material = figure
	body(trim,Vector3(-2.05,.51,.8),scene)
	var wall := BoxMesh.new()
	wall.size = Vector3(1.1,2.,1.)
	wall.material = material(Color("e89045"))
	body(wall,Vector3(.99,1.,-.56),scene)
	var sign_panel := BoxMesh.new()
	sign_panel.size = Vector3(.93,.94,.05)
	var glow := material(Color("fa8653"))
	glow.emission_enabled = true
	glow.emission = Color("ff762c")
	glow.emission_energy_multiplier = 3.8
	sign_panel.material = glow
	body(sign_panel,Vector3(1.,.58,.011),scene)
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	check(view.get_style()=="Realistic","default")
	check(view.set_style("Stylized",{"spill":1.3}) and view.style_parameters().spill==1.3,"before begin")
	for invalid in [{"unknown":2},{"spill":NAN},{"bands":1},{"bands":4.4},{"haze":-1.},
			{"shadow_color":Color(INF,.4,0.)},{"bounce_saturation":"red"},{"haze_color":true}]:
		check(not view.set_style("Stylized",invalid) and view.style_parameters().spill==1.3,"reject "+str(invalid))
	check(not view.set_style("Other"),"unknown style")
	view.set_quality(false,2./3.)
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	check(not view.has_picture(),"no picture before the first draw")
	var handle = view._light
	check(view.host_times().is_empty(),"timing disabled by default")
	view.measure_host = true
	check(not handle.set_stylized(PackedFloat32Array([1.])),"reject short native block")
	for quality in ["fast","balanced","full","balanced_again"]:
		var full: bool = quality=="full"
		view.set_quality(quality!="fast",1. if full else 2./3.)
		await frames(12)
		var inclusive := view.host_times()
		var separate := view.host_times(true)
		check(is_equal_approx(inclusive.edits,separate.edits+separate.batches+separate.projections),"host interval accounting")
		check(view.host_times()==inclusive,"timing snapshots are independent")
		check(is_equal_approx(view.style_parameters().reflection_detail,.46 if full else 0.),"quality selects detail")
		check(view.set_style("Realistic"),"restore physical")
		var original := await photo(quality+"_before")
		var tuning := {"bands":4,"bounce_saturation":1.35,"bounce_strength":.8,
			"shadow_color":Color(.39,.58,1.34),"shadow_strength":.95,"spill":1.2}
		check(view.set_style("Stylized",tuning),"apply look")
		tuning.bands = 7
		check(view.style_parameters().bands==4,"value isolation")
		var styled := await photo(quality+"_after")
		check(difference(original,styled)>.003,"visible change "+quality)
		if quality=="balanced":
			check(view.set_style("Stylized",{"reflection_detail":1.}),"enable all reflections")
			await photo("detailed")
			check(view.set_style("Stylized",{"spill":0.}),"reflection release")
			var dark := await photo("no_spill")
			check(view.set_style("Stylized",{"spill":2.}),"emitter change")
			var glow_image := await photo("spill")
			var at := Vector3(1.,0.,.4)
			var gain := sample(glow_image,at).r-sample(dark,at).r
			print("Red spill gain ",gain)
			check(gain>.025,"emitter reaches floor without new geometry")
			check(absf(sample(glow_image,Vector3(1.,.58,.04)).r-sample(dark,Vector3(1.,.58,.04)).r)<.05,"panel itself stays bright")
		check(view.set_style("Realistic"),"restore")
		var again := await photo(quality+"_restored")
		print(quality," differences ",difference(original,styled)," / ",difference(original,again))
		check(difference(original,again)<.012,"restored image "+quality)
		check(handle==view._light and view.on and view.problem.is_empty(),"live switch")
		check(view.has_picture(),"showing lit picture "+quality)
		view.restart()
		check(view.has_picture(),"ordinary restart retains the last picture")
		view.discard_picture()
		check(not view.has_picture() and not view.arrived,"hard cut hides shown and queued pictures")
		# Simulate a final capture callback from the previous scene.
		view.arrived = true
		check(view.set_style("Stylized"),"new world")
		await frames(1)
		check(not view.has_picture(),"no late pre-cut input on "+quality)
		await frames(2)
		check(view.has_picture(),"fresh frame after hard cut on "+quality)
		await frames(5)
	check(not root.has_focus() and root.current_screen==1,"display")
	view.end()
	view.discard_picture()
	check(not view.has_picture(),"nothing shown after end")
	view.queue_free()
	scene.queue_free()
	await frames(5)
	print("Stylized checks ",failures)
	quit(0 if failures.is_empty() else 1)
