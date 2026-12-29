extends "res://geometry.gd"
# A projected shadow on a painted floor, plus a narrow mask shared by
# two receivers. Confirm the output pixels, not just node settings.
func mark(at: Vector3, size: Vector3, color: Color) -> Decal:
	var decal := Decal.new()
	var image := Image.create(32,32,false,Image.FORMAT_RGBA8)
	image.fill(color)
	image.generate_mipmaps()
	decal.texture_albedo = ImageTexture.create_from_image(image)
	decal.size = size
	decal.position = at
	scene.add_child(decal)
	return decal

func dark(image: Image, p: Vector3) -> bool:
	return sample(image,p).get_luminance() < .30

func inspect(image: Image, a: Vector3, b: Vector3, c: Vector3, d: Vector3):
	print("Samples ",sample(image,a)," ",sample(image,b)," ",sample(image,c)," ",sample(image,d))

func animate_mark(marking: Decal, quiet: bool, label: String):
	var origin := marking.position
	for i in 21:
		marking.position = origin + Vector3(.016*i,0.,0.)
		await frames(1)
	var rest: int = view.image_status()["still_frames"]
	print(label," still frames ",rest)
	check((rest>10 if quiet else rest<2),label)
	marking.position = origin

func test():
	out = "res://.lab/decals"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(6.4,.05,60.)
	camera.look_at_from_position(Vector3(0,9,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current = true
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,8,1),Vector3.ZERO)
	sun.shadow_enabled = true
	sun.light_energy = 2.1
	var floor_tile := PlaneMesh.new()
	floor_tile.size = Vector2(4.3,5.8)
	floor_tile.material = material(Color("dcdad5"))
	var left := body(floor_tile,Vector3(-2.2,0,0),scene)
	var right := body(floor_tile,Vector3(2.2,0,0),scene)
	right.layers = 2
	var a := Vector3(-1.95,0,-1.1)
	var b := Vector3(1.95,0,-1.1)
	var c := Vector3(-1.95,0,1.1)
	var d := Vector3(1.95,0,1.1)
	var shadow_mark := mark(a,Vector3(1.28,.5,1.28),Color("141414"))
	var select := mark((c+d)*.5,Vector3(6.,.5,1.25),Color("061519"))
	select.cull_mask = 2
	var standard := await photo("standard")
	inspect(standard,a,b,c,d)
	check(dark(standard,a) and not dark(standard,b) and not dark(standard,c) and dark(standard,d),"reference layer masks")
	root.add_child(view)
	view.shaders = ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance = false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	var initial := await photo("initial")
	inspect(initial,a,b,c,d)
	check(dark(initial,a) and not dark(initial,b),"contact decal")
	check(absf(sample(initial,a).r-sample(standard,a).r)<.045,"lit once on the floor, never over the output")
	check(not dark(initial,c) and dark(initial,d),"selective decal")
	shadow_mark.position = b
	select.cull_mask = 1048575 & ~2
	var changed := await photo("moved")
	inspect(changed,a,b,c,d)
	check(not dark(changed,a) and dark(changed,b),"moving projection")
	check(dark(changed,c) and not dark(changed,d),"live exclusion")
	select.cull_mask = 0
	shadow_mark.hide()
	var clear := await photo("clear")
	await animate_mark(shadow_mark,true,"invisible projector allows accumulation")
	await animate_mark(select,true,"empty receiver mask allows accumulation")
	check(not dark(clear,b) and not dark(clear,d) and not dark(clear,c),"visibility and empty mask")
	select.cull_mask = 1048575 & ~1
	await frames(3)
	scene.remove_child(select)
	check(select.cull_mask==(1048575 & ~1) and select.layers==1,"detach keeps latest mask")
	select.free()
	shadow_mark.show()
	var added := mark(c,Vector3(1.3,.7,1.3),Color("161313"))
	added.layers = 8
	var extra := await photo("extra")
	check(dark(extra,b) and dark(extra,c) and not dark(extra,d),"runtime addition")
	check(view.image_status()["still_frames"]>10,"stationary projection converges")
	await animate_mark(added,false,"visible projector ends accumulation")
	camera.cull_mask &= ~8
	var hidden := await photo("off_camera")
	check(dark(hidden,b) and not dark(hidden,c),"camera excludes projection")
	await animate_mark(added,true,"excluded projector allows accumulation")
	camera.cull_mask |= 8
	var recovered := await photo("recovered")
	check(dark(recovered,c),"projector returns at its current position")
	var lamp := mark(d,Vector3(1.3,.7,1.3),Color("090909"))
	lamp.cull_mask = 2
	var image := Image.create(32,32,false,Image.FORMAT_RGBA8)
	image.fill(Color("ff310c"))
	image.generate_mipmaps()
	lamp.texture_emission = ImageTexture.create_from_image(image)
	lamp.emission_energy = 2.3
	var evening := await photo("light")
	var emitted := sample(evening,d)
	print("Light ",emitted)
	check(emitted.r>.72 and emitted.r>emitted.b+.35,"emission on non-emissive material")
	if OS.get_environment("AETHER_REQUIRE_NATIVE_DECALS")=="1":
		check(view._watched_mask==camera.cull_mask,"native decal scan is available")
	# Rolling one contact mark must not clear a distant emissive receiver.
	await animate_mark(added,false,"motion only with an emissive neighbour")
	check((right.layers & view.EMIT)!=0,"retains projection outside changed subset")
	var hot := lamp.texture_emission
	lamp.texture_emission = null
	await frames(4)
	check((right.layers & view.EMIT)==0,"retire projected light without removing node")
	lamp.texture_emission = hot
	await frames(4)
	check((right.layers & view.EMIT)!=0,"restore projected light")
	view.native_decals = false
	await animate_mark(added,false,"full projection scan")
	check(view._watched_mask<0,"forget old projection snapshots")
	view.native_decals = true
	await frames(18)
	added.modulate = Color(.72,.8,1.,.5)
	await frames(2)
	check(view.image_status()["still_frames"]<3,"tint without a transform change")
	added.modulate = Color.WHITE
	lamp.queue_free()
	await frames(5)
	check(not (left.layers & view.EMIT) and not (right.layers & view.EMIT),"emission retired")
	view.end()
	var restored := await photo("restored")
	check(dark(restored,b) and dark(restored,c) and not dark(restored,d),"returned to Godot")
	check(left.layers==1 and right.layers==2 and added.layers==8 and shadow_mark.layers==1,"layers restored")
	check(added.cull_mask==1048575 and shadow_mark.cull_mask==1048575,"masks restored")
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Decal checks ",failures)
	quit(0 if failures.is_empty() else 1)
