extends "res://geometry.gd"
# Exercise the light path with no indirect bounce or ambient light to mask mistakes.
func test():
	out = "res://.lab/lights"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		print("Need a second display, no focus and Metal.")
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(5.5,.05,80.)
	camera.look_at_from_position(Vector3(0,5,5),Vector3.ZERO)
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
	floor_mesh.material = material(Color("aaa8a3"))
	body(floor_mesh,Vector3.ZERO,scene)
	var cube := BoxMesh.new()
	cube.size = Vector3(.7,.7,.7)
	cube.material = material(Color("514c42"))
	var housing := body(cube,Vector3(-1.8,1.25,0),scene)
	var lamp := OmniLight3D.new()
	lamp.position = housing.position
	lamp.light_energy = 3.
	lamp.omni_range = 3.
	lamp.shadow_enabled = false
	scene.add_child(lamp)
	var red := body(cube,Vector3(1.2,.55,0),scene)
	var glow := material(Color("070707"))
	glow.emission_enabled = true
	glow.emission = Color(1,.16,.05)
	glow.emission_energy_multiplier = .28
	red.material_override = glow
	var blue := body(cube,Vector3(2.45,.55,0),scene)
	var ink := ShaderMaterial.new()
	ink.shader = Shader.new()
	ink.shader.code = """shader_type spatial;
// void light() in a comment is not a lighting function.
void fragment() { ALBEDO=vec3(.2); EMISSION=vec3(.015,.024,.45); }"""
	blue.material_override = ink
	await frames(6)
	var godot := await photo("standard")
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print("Cannot start: ",view.problem)
		quit(2)
		return
	var open := await photo("open")
	check(view._native.is_empty(),"ignored comment containing light()")
	var target := Vector3(-1.8,0,.95)
	lamp.shadow_enabled = true
	var closed := await photo("closed")
	var off := sample(closed,target).get_luminance()
	var on := sample(open,target).get_luminance()
	print("fixture incident light ",on," -> ",off)
	check(on>off+.16 and on>.2,"unshadowed lamp inside solid fixture lights ground")
	lamp.shadow_opacity = .75
	var partial := sample(await photo("partial"),target).get_luminance()
	print("fixture partial ",partial)
	check(partial>off+.04 and partial<on-.04,"partially opaque shadow")
	lamp.shadow_opacity = 1.
	lamp.distance_fade_enabled = true
	lamp.distance_fade_begin = 28.
	lamp.distance_fade_length = 4.
	lamp.distance_fade_shadow = maxf(.01,camera.global_position.distance_to(lamp.global_position)-2.)
	var middle := sample(await photo("mid_fade"),target).get_luminance()
	check(middle>partial and middle<on-.02,"continuous shadow fade before light fade")
	lamp.shadow_enabled = false
	lamp.distance_fade_enabled = true
	lamp.distance_fade_begin = 1.
	lamp.distance_fade_length = 1.
	var faded := await photo("faded")
	check(sample(faded,target).get_luminance()<on-.16,"distant bulb faded")
	for item in [red,blue]:
		var actual := sample(faded,item.position)
		var expected := sample(godot,item.position)
		print("emission ",expected," vs ",actual)
		check(absf(actual.r-expected.r)+absf(actual.b-expected.b)<.10,"emission below white "+item.name)
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Light checks ",failures)
	quit(0 if failures.is_empty() else 1)
