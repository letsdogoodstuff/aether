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
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Falloff checks ",failures)
	quit(0 if failures.is_empty() else 1)
