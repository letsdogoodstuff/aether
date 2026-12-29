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
	# The frosted blue and red panel remains visible in Fast. Only
	# radiance reads its emission image a second time in the floor.
	var before := view.image_status()
	check(before.ray_pictures==1 and before.registered_pictures==1,"one emission image available to rays")
	view.set_quality(false,1.)
	var direct := await photo("direct")
	var direct_red := sample(direct,stand.position+Vector3.LEFT*.8)
	var direct_blue := sample(direct,stand.position+Vector3.RIGHT*.8)
	check(direct_red.r>direct_red.b+.5 and direct_blue.b>direct_blue.r+.5,"visible print survives Fast")
	check(view.image_status().ray_pictures==0 and view.image_status().registered_pictures==1,"Fast omits the duplicate opaque upload")
	view.set_quality(true,1.)
	var again := await photo("restored")
	var red_again := sample(again,left)
	var blue_again := sample(again,right)
	check(red_again.r>red_again.b+.14 and blue_again.b>blue_again.r+.14,"radiance reflection returns without re-registration")
	check(view.image_status().ray_pictures==1,"restored emission texture")
	# The separate picture of what glows is only drawn while some of it can be seen.
	var home := stand.position
	check(view._dark.render_target_update_mode==SubViewport.UPDATE_ALWAYS,"glow picture for an emitter in view")
	stand.position = camera.position+camera.basis.z*6.
	await frames(4)
	check(view._dark.render_target_update_mode==SubViewport.UPDATE_DISABLED,"none for an emitter behind the camera")
	stand.position = home
	await frames(1)
	check(view._dark.render_target_update_mode==SubViewport.UPDATE_ALWAYS,"again as soon as it is back")
	view.jump()
	var back := await photo("back")
	check(absf(sample(back,home+Vector3.LEFT*.8).r-source_red.r)<.03 and absf(sample(back,left).r-red_again.r)<.05,"the same picture after its return")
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
	# Compare the mirror image of a material with baked pigment against a
	# neutralized scan over paint, including a later live change of grade.
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,5,5),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 1.5
	var scan := Image.create_empty(64,32,false,Image.FORMAT_RGBA8)
	scan.fill(Color(.04,.04,.04).linear_to_srgb())
	scan.fill_rect(Rect2i(32,0,32,32),Color(.46,.46,.46).linear_to_srgb())
	var detail := ImageTexture.create_from_image(scan)
	var layer := material(Color.WHITE)
	# .4 * mix(1, scan / .25, .6) yields .1984 and .6016.
	scan.fill(Color(.1984,.1984,.1984).linear_to_srgb())
	scan.fill_rect(Rect2i(32,0,32,32),Color(.6016,.6016,.6016).linear_to_srgb())
	layer.albedo_texture = ImageTexture.create_from_image(scan)
	stand.material_override = layer
	view.refresh(stand)
	view.jump()
	var baked := await photo("baked")
	var grade := Color(.4,.4,.4)
	var coat := {"texture":detail,"texture_mean":Color(.25,.25,.25),"texture_strength":.6,"texture_revision":0,"color":grade,"dynamic":true}
	view.look = func(_item,_index,m):
		if m!=layer:return {}
		return coat
	view.refresh(stand)
	view.jump()
	var mix_image := await photo("detail")
	var baseline := sample(baked,right).get_luminance()
	var reflected := sample(mix_image,right).get_luminance()
	var low := sample(mix_image,left).get_luminance()
	print("Neutral scan, dark ",low," light ",reflected," baked ",baseline)
	check(reflected>low+.022,"visible detail in reflection")
	check(absf(reflected-baseline)<.03 and absf(low-sample(baked,left).get_luminance())<.03,"normalized detail matches baked paint")
	var slot: int = view._surface_ids.get(layer,-1)
	check(slot>=0 and view._texture_gain.size()==1,"dynamic detail tracked once")
	if slot>=0:
		var first_id := int(view._surfaces[slot*view.SURFACE+8])
		check((int(view._surfaces[slot*view.SURFACE+11]) & 4)!=0,"normalized paint advertises the streaming fallback")
		coat.turn = Vector4(1.,1.,.5,0.)
		view.refresh(stand)
		view.prepare_geometry()
		check(int(view._surfaces[slot*view.SURFACE+8])==first_id and view._picture_rows.get(first_id)==1,"UV-only refresh retains the sole registered scan")
		coat.erase("turn")
		view.refresh(stand)
		view.prepare_geometry()
		view.update_surface(layer,{"color":grade*.5})
		view.update_surface(layer,{"roughness":.7})
		check(is_equal_approx(view._surfaces[slot*view.SURFACE],.56),"gain applied once to the live color")
		# Refresh two users in succession. The second keeps the slot alive
		# while the first is re-attached. The old scan must still retire.
		var beside := body(panel,Vector3(4.,1.25,0),scene)
		beside.material_override = layer
		await frames(4)
		check(view._surface_rows.get(slot)==2 and view._pictures.size()==1,"two users share the detail scan")
		var previous := int(view._surfaces[slot*view.SURFACE+8])
		view.refresh(stand)
		view.refresh(beside)
		view.prepare_geometry()
		check(view._surface_rows.get(slot)==2 and int(view._surfaces[slot*view.SURFACE+8])==previous,"refresh all users without reuploading")
		coat.texture_strength=1.
		view.refresh(stand)
		view.refresh(beside)
		await frames(4)
		var id := int(view._surfaces[slot*view.SURFACE+8])
		check(id>0 and id!=previous and view._pictures.size()==1 and not view._picture_keys.has(previous),"refresh replaces shared scan")
		check(view._texture_gain.get(slot)==Color(4.,4.,4.) and view._picture_rows.get(id)==1,"one normalized grade for both users")
		coat.texture_mean=Color(.5,.5,.5)
		view.refresh(stand)
		await frames(4)
		check(view._texture_gain.get(slot)==Color(2.,2.,2.) and view._picture_rows.get(id)==1,"mean changes without another upload")
		coat.texture_strength=0.
		coat.glow_texture=detail
		view.refresh(beside)
		await frames(4)
		check(view._surfaces[slot*view.SURFACE+8]==0 and view._surfaces[slot*view.SURFACE+9]==id and not view._texture_gain.has(slot),"map survives transfer to emission")
		# Clamping a dark scan to [.3, 1.7] at .72 gives the original
		# .1984 / .6016 swatches. Keep coverage independent of pigment.
		coat.erase("glow_texture")
		coat.texture_strength=.72
		coat.texture_mean=Color(.25,.25,.25)
		coat.texture_range=Vector2(.3,1.7)
		coat.texture_saturation=0.
		view.refresh(stand)
		view.jump()
		var limited := await photo("limited")
		check(is_equal_approx(view._texture_gain.get(slot,Color.WHITE).r,1.504),"bounded multiplier")
		check((int(view._surfaces[slot*view.SURFACE+11]) & 4)!=0,"bounded dark paint retains the streaming fallback")
		check(absf(sample(limited,right).get_luminance()-baseline)<.03 and absf(sample(limited,left).get_luminance()-low)<.03,"clamped scan matches baked paint")
		var last_id := int(view._surfaces[slot*view.SURFACE+8])
		scan.fill(Color.RED)
		scan.fill_rect(Rect2i(32,0,32,32),Color.CYAN)
		detail.update(scan)
		coat.texture_revision=1
		view.refresh(stand)
		view.jump()
		var grey := await photo("grey")
		var muted := sample(grey,right)
		check(maxf(absf(muted.r-muted.b),absf(muted.r-muted.g))<.04,"remove pigment before filtering")
		check(not view._picture_keys.has(last_id) and view._pictures.size()==1,"in-place update retires the old revision")
		beside.queue_free()
		await frames(2)
		coat.erase("texture_revision")
		view.refresh(stand)
		view.prepare_geometry()
		var legacy := int(view._surfaces[slot*view.SURFACE+8])
		view.refresh(stand)
		view.prepare_geometry()
		check(legacy>0 and not view._picture_keys.has(legacy),"refresh rereads unversioned paint after the last user")
	view.look = Callable()
	stand.queue_free()
	await frames(4)
	check(view._pictures.is_empty() and view._picture_keys.is_empty() and view._picture_rows.is_empty() and view._texture_gain.is_empty(),"retire the last image and its grade")
	# Cutout registration, sharing and retirement, without a scene reload.
	ground.material_override = material(Color("bcbcbc"))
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
	check(view.image_status().ray_pictures==1,"Fast includes the shared cutout mask")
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
