extends "res://geometry.gd"
# Every corner of the test print is black. The colored bars seen in the
# polished floor and the slot in the cast shadow require sampling between UVs.
func test():
	out = "res://.lab/textures"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_perspective(33.,.05,80.)
	camera.look_at_from_position(Vector3(0,1.9,8.),Vector3.ZERO)
	camera.current = true
	var world := WorldEnvironment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color("090a0c")
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	world.environment = env
	scene.add_child(world)
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(20,20)
	var gloss := material(Color("171717"))
	gloss.roughness = .025
	gloss.metallic = .5
	floor_mesh.material = gloss
	var ground := body(floor_mesh,Vector3.ZERO,scene)
	var panel := QuadMesh.new()
	panel.size = Vector2(3.2,1.25)
	var ink := material(Color.BLACK)
	ink.emission_enabled = true
	ink.emission = Color.WHITE
	ink.emission_operator = BaseMaterial3D.EMISSION_OP_MULTIPLY
	ink.emission_energy_multiplier = 2.
	var swatch := Image.create_empty(256,128,false,Image.FORMAT_RGBA8)
	swatch.fill(Color.BLACK)
	swatch.fill_rect(Rect2i(16,12,104,104),Color("f61607"))
	swatch.fill_rect(Rect2i(136,12,104,104),Color("054aff"))
	ink.emission_texture = ImageTexture.create_from_image(swatch)
	panel.material = ink
	var stand := body(panel,Vector3(0,1.25,0),scene)
	root.add_child(view)
	view.environment = env
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	var a := await photo("mirror")
	var left := Vector3(-.8,-1.25,0)
	var right := Vector3(.8,-1.25,0)
	var red := sample(a,left)
	var blue := sample(a,right)
	var source_red := sample(a,stand.position+Vector3.LEFT*.8)
	var source_blue := sample(a,stand.position+Vector3.RIGHT*.8)
	check(source_red.r>source_red.b+.5 and source_blue.b>source_blue.r+.5,"reflection matches visible print")
	print("Ray hit colors ",red," ",blue)
	check(red.r>red.b+.14 and blue.b>blue.r+.14,"sample the two colors inside a quad")
	view.emission_spill = .1
	var b := await photo("dim")
	check(sample(b,left).r<red.r-.06 and sample(b,right).b<blue.b-.06,"live spill changes ray hits")
	check(absf(sample(a,stand.position+Vector3.LEFT*.8).r-sample(b,stand.position+Vector3.LEFT*.8).r)<.03,"spill preserves primary paint")
	ink.emission_operator = BaseMaterial3D.EMISSION_OP_ADD
	ink.emission = Color(0,.59,0)
	view.emission_spill = 1.
	view.refresh(stand)
	view.jump()
	var added := await photo("added")
	check(sample(added,left).g>red.g+.1 and sample(added,right).g>blue.g+.1,"add color to a textured emitter")
	check(sample(added,left).r>sample(added,left).b+.13,"additive emitter retains red paint")
	# Cutout registration, sharing and retirement, without a scene reload.
	stand.queue_free()
	await frames(4)
	check(view._pictures.is_empty(),"retire the unreferenced light texture")
	ground.material_override = material(Color("bcbcbc"))
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,5,5),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 1.5
	var card := PlaneMesh.new()
	card.size = Vector2(4,1.2)
	var cut := material(Color.WHITE)
	cut.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA_SCISSOR
	swatch.fill(Color.WHITE)
	swatch.fill_rect(Rect2i(112,0,32,128),Color.TRANSPARENT)
	cut.albedo_texture = ImageTexture.create_from_image(swatch)
	card.material = cut
	var one := body(card,Vector3(0,1,0),scene)
	var two := body(card,Vector3(0,1,2),scene)
	camera.set_orthogonal(6.,.05,80.)
	camera.look_at_from_position(Vector3(0,9,2),Vector3.ZERO)
	view.set_quality(false,1.)
	view.restart()
	var c := await photo("slot")
	var lit := sample(c,Vector3(0,0,-1)).get_luminance()
	var dark := sample(c,Vector3(.76,0,-1)).get_luminance()
	print("Cutout luminance ",lit," ",dark)
	check(lit>dark+.23,"rays pass through alpha slot")
	check(view._pictures.size()==1,"two instances, one upload")
	# An eyelash card in a skinned figure uses the same sampled alpha as
	# the StandardMaterial3D slot. Keep the second instance as a control.
	var lace := ShaderMaterial.new()
	lace.shader = preload("res://addons/aether/aether_figure.gdshader")
	lace.set_shader_parameter("pattern",cut.albedo_texture)
	lace.set_shader_parameter("cutoff",cut.alpha_scissor_threshold)
	one.material_override = lace
	view.refresh(one)
	var through := await photo("ink_slot")
	var open := sample(through,Vector3(0,0,-1)).get_luminance()
	check(open>dark+.23 and view._pictures.size()==1,"figure mask shares the cutout texture")
	lace.set_shader_parameter("cutoff",0.)
	view.refresh(one)
	var solid := await photo("ink_solid")
	check(open>sample(solid,Vector3(0,0,-1)).get_luminance()+.23,"zero cutoff closes the slot")
	one.queue_free()
	await frames(4)
	check(view._pictures.size()==1,"retained texture still in use")
	two.queue_free()
	await frames(4)
	check(view._pictures.is_empty() and view._surface_rows.size()==1,"retired texture and material")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Texture checks ",failures)
	quit(0 if failures.is_empty() else 1)
