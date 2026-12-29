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

var held: Array[bool] = []

func _hold_test() -> void:
	var goal := view.hold_window(3)
	held.append(goal)
	check(view.hold_window(3)==goal,"idempotent pending hold")

func _resize_test() -> void:
	await process_frame
	var screen := root.get_viewport_rid()
	var normal := RenderingServer.viewport_get_update_mode(screen)
	check(normal!=RenderingServer.VIEWPORT_UPDATE_DISABLED,"window active before resize")
	var last := root.get_texture().get_image().get_data()
	RenderingServer.frame_pre_draw.connect(_hold_test)
	for i in 4:
		view.set_quality(not view.radiance,view.scale)
		await RenderingServer.frame_post_draw
		check(not view.has_picture(),"no previous picture after resize "+str(i))
		if i < 3:
			check(last==root.get_texture().get_image().get_data(),"retain last lit image "+str(i))
		await process_frame
		check(RenderingServer.viewport_get_update_mode(screen)==normal,"restore the window "+str(i))
	RenderingServer.frame_pre_draw.disconnect(_hold_test)
	check(held==[true,true,true,false],"bound consecutive holds")
	await frames(4)
	check(view.has_picture() and not view.hold_window(),"can present after a burst")
	# Exercise cancellation within the same frame without drawing an old
	# camera into the new view. Explicit hard cuts must take precedence.
	view._hide_picture()
	check(view.hold_window(),"new budget after presenting")
	view.discard_picture()
	check(not view.hold_window(),"forbid a hold across a hard cut")
	check(RenderingServer.viewport_get_update_mode(screen)==normal,"hard cut releases held window")
	await frames(4)
	check(view.has_picture(),"draw again after a hard cut")
	view._hide_picture()
	check(view.hold_window(),"hold before stopping")
	view.end()
	check(RenderingServer.viewport_get_update_mode(screen)==normal,"end releases held window")

func _sky_start_test() -> void:
	await frames(2)
	env.background_mode = Environment.BG_SKY
	env.sky = Sky.new()
	var paint := ProceduralSkyMaterial.new()
	paint.sky_top_color = Color(.42,.62,.96)
	paint.sky_horizon_color = Color(.7,.82,1.)
	env.sky.sky_material = paint
	view.set_quality(false,2./3.)
	if not view.begin(camera):
		check(false,"restart with real sky "+view.problem)
		return
	var first := -1
	for i in 8:
		await RenderingServer.frame_post_draw
		if not view.has_picture():
			continue
		first = i
		check(view._sky_wait==0,"present only after initial sky")
		var photo := root.get_texture().get_image()
		check(photo.get_pixel(photo.get_width()-60,8).get_luminance()>.12,"sky visible on first picture")
		break
	check(first>=0,"first sky arrives without stalling")
	view.end()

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
	await _resize_test()
	view.discard_picture()
	check(not view.has_picture(),"nothing shown after end")
	await _sky_start_test()
	view.queue_free()
	scene.queue_free()
	await frames(5)
	print("Stylized checks ",failures)
	quit(0 if failures.is_empty() else 1)
