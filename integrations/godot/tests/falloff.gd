extends "res://geometry.gd"
# Compare an actual Godot light against the bridge. Deliberately include a short
# throw inside a display case. A fit at half range alone fails this test.
const STEPS = [.0,.41,.83,1.32,2.05,2.68,3.04]
var path := "standard"
var globe := OmniLight3D.new()
var cone := SpotLight3D.new()

func profile(label: String) -> Array:
	var source := await photo(path+"_"+label)
	var values := []
	for x: float in STEPS:
		values.append(snappedf(sample(source,Vector3.RIGHT*x).get_luminance(),.001))
	print(path," ",label," ",values)
	return values

func scale_study() -> Dictionary:
	var curves := {}
	cone.hide()
	globe.show()
	globe.light_specular = 0.
	for i in 3:
		globe.omni_attenuation = [.0,1.,2.][i]
		curves[i] = await profile("decay"+str(i))
	globe.omni_attenuation = 1.
	globe.light_specular = .32
	curves.specular = await profile("highlight")
	globe.hide()
	cone.show()
	for a in 2:
		cone.spot_angle_attenuation = [.4,2.][a]
		curves[a+3] = await profile("rim"+str(a))
	return curves

func fill_study():
	# A lamp beneath the plane cannot contribute to its direct diffuse lobe.
	# Isolate the optional response in the absence of both sky and highlights.
	cone.hide()
	globe.show()
	globe.position.y = -.51
	globe.light_specular = 0.
	globe.light_color = Color(1.,.53,.28)
	globe.light_indirect_energy = 1.
	check(view._lamp_rows().size()==25 and view._lamp_rows()[23]>=0.,"no fill by default")
	var baseline := await profile("below")
	globe.set_meta(&"aether_fast_fill",.3)
	var fill := await profile("fill")
	var tint := sample(await photo("tint"),Vector3.ZERO)
	check(fill[0]>baseline[0]+.03 and fill[2]>fill[4] and fill[4]>fill[-1],"diffuse return inside light range")
	check(absf(fill[-1]-baseline[-1])<.01,"finite reach")
	check(tint.r>tint.g and tint.g>tint.b,"follows lamp color")
	globe.light_indirect_energy = 0.
	var none := await profile("indirect_zero")
	check(absf(none[0]-baseline[0])<.01,"no indirect energy")
	globe.light_indirect_energy = 1.
	globe.shadow_enabled = true
	var shadowed := await profile("shadowed_fill")
	check(absf(shadowed[0]-baseline[0])<.01,"no fill on shadow casters")
	globe.shadow_enabled = false
	view.set_quality(true,1.)
	await frames(10)
	check(view.on and view.radiance and not view.using_radiance and view.problem.is_empty(),"orthographic direct fallback")
	var top_down := await profile("ortho")
	check(absf(top_down[0]-fill[0])<.02,"orthographic direct picture")
	for i in 2:
		camera.set_perspective(47.5,.05,80.)
		await frames(16)
		var row := view._lamp_rows()
		check(view.on and view.using_radiance and row.size()==25 and row[23]>=0,"no approximate fill during ray-traced bounce")
		check(view.problem.is_empty() and view._quad.visible,"perspective picture")
		camera.set_orthogonal(4.4,.05,80.)
		await frames(16)
		check(view.on and not view.using_radiance and view.radiance and view._quad.visible,"top view again")
	view.set_quality(false,2./3.)
	var again := await profile("fill_return")
	check(absf(again[0]-fill[0])<.02,"preserved on quality change")
	globe.remove_meta(&"aether_fast_fill")
	var off := await profile("fill_off")
	check(absf(off[0]-baseline[0])<.01,"reversible")

# One local lamp represents a luminous surface only in the direct pass.
# Load it while the view is running, as a game does on entering a room.
func direct_study():
	globe.hide()
	cone.hide()
	var lamp := OmniLight3D.new()
	lamp.layers = 0
	lamp.light_bake_mode = Light3D.BAKE_DISABLED
	lamp.light_specular = 0.
	lamp.position.y = .51
	lamp.light_energy = .49
	lamp.omni_range = 3.
	lamp.set_meta(&"aether_direct_only",true)
	scene.add_child(lamp)
	var lit := await profile("direct_only")
	check(lit[0] > .1 and view._lamp_rows().size()==25,"direct proxy")
	camera.set_perspective(47.5,.05,80.)
	view.set_quality(true,2./3.)
	var dark := sample(await photo("radiance_without_proxy"),Vector3.ZERO)
	check(view.using_radiance and view._lamp_rows().is_empty() and dark.get_luminance()<.02,"no double light in radiance")
	lamp.set_meta(&"aether_direct_only",false)
	var normal := sample(await photo("radiance_with_lamp"),Vector3.ZERO)
	check(view._lamp_rows().size()==25 and normal.get_luminance()>.1,"runtime opt-out")
	lamp.set_meta(&"aether_direct_only",true)
	view.set_quality(true,1.)
	await frames(12)
	check(view._lamp_rows().is_empty(),"native radiance")
	cone.set_meta(&"aether_direct_only",true)
	cone.show()
	await frames(4)
	check(view._lamp_rows().is_empty(),"a spot can stand in for a narrow emitter")
	camera.set_orthogonal(4.4,.05,80.)
	await frames(6)
	check(view._lamp_rows().size()==50,"both proxies available without radiance")
	cone.hide()
	var again := await profile("direct_only_return")
	check(not view.using_radiance and absf(again[0]-lit[0])<.02,"orthographic fallback uses proxy")
	lamp.hide()
	await frames(4)
	check(view._lamp_rows().is_empty(),"hidden proxy stays dark")
	lamp.show()
	view.end()
	var native := await profile("standard_without_proxy")
	check(lamp.layers==0 and native[0]<.02,"native renderer restored the zero layer mask")


func test():
	out = "res://.lab/falloff"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		print("Need a second display, no focus and Metal.")
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(4.4,.05,80.)
	camera.look_at_from_position(Vector3(0,5,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color.BLACK
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	world.environment = env
	scene.add_child(world)
	sun.free()
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(18,18)
	var surface := material(Color("9a9a9a"))
	surface.roughness = .4
	floor_mesh.material = surface
	body(floor_mesh,Vector3.ZERO,scene)
	for light: Light3D in [globe,cone]:
		scene.add_child(light)
		light.position.y = .51
		light.light_specular = 0.
		light.light_energy = .49
		light.shadow_enabled = false
	globe.omni_range = 3.
	cone.rotation_degrees.x = -90.
	cone.spot_angle = 72.
	cone.spot_range = 3.
	cone.spot_attenuation = .83
	await frames(6)
	var expected := await scale_study()
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print("Cannot start: ",view.problem)
		quit(2)
		return
	path = "aether"
	var actual := await scale_study()
	for i in 5:
		for j in STEPS.size():
			check(absf(actual[i][j]-expected[i][j])<.048,"curve %s at %s m"%[i,STEPS[j]])
	check(actual.specular[0]>actual[1][0]+.061,"per-light specular gain")
	check(absf(actual.specular[3]-actual[1][3])<.043,"local highlight")
	check(actual[3][2]>actual[4][2]+.047,"spot edge variation")
	# The square of the distance, whatever attenuation the lamp has in Godot.
	cone.hide()
	globe.show()
	globe.light_specular = 0.
	globe.omni_attenuation = 1.
	view.physical_lamps = true
	var natural := await profile("physical")
	for j in STEPS.size():
		var full: float = actual[2][j]
		if full>.02 and full<.5:
			check(natural[j]>full+.01,"a physical lamp of 3 m is half as bright again at %s m"%STEPS[j])
	var row := view._lamp_rows()
	check(is_equal_approx(row[21],2.) and is_equal_approx(row[15],globe.light_color.srgb_to_linear().r*globe.light_energy*1.5),"as bright as in Godot at half its range")
	view.physical_lamps = false
	globe.light_specular = .32
	globe.hide()
	cone.show()
	await fill_study()
	await direct_study()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Falloff checks ",failures)
	quit(0 if failures.is_empty() else 1)
