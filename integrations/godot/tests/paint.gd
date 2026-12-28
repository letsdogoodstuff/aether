extends "res://geometry.gd"
# One mesh, one material and two adjacent coloured panes. A ray reflected
# from the floor must recover the paint of the pane it actually meets.
var pane := ShaderMaterial.new()
var strength := 2.
var cast := true
var tinted := true

func paint(_node: GeometryInstance3D, _surface: int, m: Material) -> Dictionary:
	if m!=pane: return {}
	return {"dynamic":true, "color":Color.BLACK, "vertex_colors":1, "glow":Color.WHITE*strength,
		"glow_vertex_colors":tinted, "glow_lights":cast}

func panes() -> ArrayMesh:
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	for i in 2:
		var tint := Color(1,.012,.005,.2) if i==0 else Color(.006,.024,1,.85)
		for at in [Vector2(0,0),Vector2(0,1),Vector2(1,1),Vector2(0,0),Vector2(1,1),Vector2(1,0)]:
			st.set_color(tint)
			st.set_normal(Vector3.BACK)
			st.add_vertex(Vector3((i+at.x-1)*1.6,(at.y-.5)*1.25,0))
	st.set_material(pane)
	return st.commit()

func test():
	out = "res://.lab/paint"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	sun.free()  # This fixture uses the luminous paint alone.
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_perspective(33.,.05,80.)
	camera.look_at_from_position(Vector3(0,1.9,8.),Vector3.ZERO)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color.BLACK
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	world.environment = env
	scene.add_child(world)
	var plane := PlaneMesh.new()
	plane.size = Vector2(20,20)
	var gloss := material(Color("171717"))
	gloss.roughness = .025
	gloss.metallic = .5
	plane.material = gloss
	var floor_node := body(plane,Vector3.ZERO,scene)
	pane.shader = Shader.new()
	pane.shader.code = """shader_type spatial;
uniform float strength;
uniform bool tint;
void fragment() {
	ALBEDO=vec3(0.);
	EMISSION=(tint ? COLOR.rgb : vec3(1.))*strength;
}"""
	pane.set_shader_parameter("tint",tinted)
	pane.set_shader_parameter("strength",strength)
	var lamp := body(panes(),Vector3(0,1.25,0),scene)
	root.add_child(view)
	view.environment = env
	view.look = paint
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	var left := Vector3(-.8,-1.25,0)
	var right := Vector3(.8,-1.25,0)
	var lit := await photo("mirror")
	var red := sample(lit,left)
	var blue := sample(lit,right)
	print("Mirror RGB ",red," ",blue)
	check(red.r>red.b+.15 and blue.b>blue.r+.15,"coloured reflections from one painted surface")
	check(sample(lit,lamp.position+Vector3.LEFT*.8).r>.9,"vertex alpha is not luminous power")
	pane.set_shader_parameter("strength",0.)
	view.update_surface(pane,{"glow":Color.BLACK})
	var dark := await photo("off")
	check(sample(dark,left).r<red.r-.09 and sample(dark,right).b<blue.b-.09,"switch off in reflections")
	pane.set_shader_parameter("strength",strength)
	view.update_surface(pane,{"glow":Color.WHITE*strength})
	var again := await photo("on")
	check(sample(again,left).r>red.r-.045 and sample(again,right).b>blue.b-.045,"paint survives live switch")
	cast = false
	view.refresh(lamp)
	view.jump()
	var only := await photo("visible_only")
	check(sample(only,left).r>red.r-.045 and sample(only,right).b>blue.b-.045,"keep visible-only reflections")
	floor_node.material_override = material(Color("cfcfcf"))
	view.refresh(floor_node)
	view.restart()
	var test_spot := Vector3(-.81,0,.76)
	await frames(40)
	var unlit := sample(await photo("no_bounce"),test_spot)
	cast = true
	view.refresh(lamp)
	view.jump()
	await frames(70)
	var diffuse := await photo("bounce")
	var warm := sample(diffuse,test_spot)
	var cool := sample(diffuse,test_spot*Vector3(-1,1,1))
	print("Diffuse RGB ",warm," ",cool," vs ",unlit)
	check(warm.r>unlit.r+.12 and warm.r>warm.b+.06 and cool.b>cool.r+.06,"painted diffuse spill or a separate bulb")
	tinted = false
	pane.set_shader_parameter("tint",false)
	view.refresh(lamp)
	view.restart()
	await frames(70)
	var white := sample(await photo("untinted"),test_spot)
	check(absf(white.r-white.b)<.045 and white.b>warm.b+.04,"independent untinted emission by default")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Paint checks ",failures)
	quit(0 if failures.is_empty() else 1)
