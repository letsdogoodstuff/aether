extends "res://geometry.gd"
# A brushed panel and a narrow strip in a moving room. The viewer is
# looking up, so translating the room changes world-space view depth
# even though the reflection stays put on the screen.
var cabin:=Node3D.new()

func box(where:Vector3,size:Vector3,colour:Color)->MeshInstance3D:
	var slab:=BoxMesh.new()
	slab.size=size
	slab.material=material(colour)
	var item:=body(slab,where,cabin)
	item.gi_mode=GeometryInstance3D.GI_MODE_DYNAMIC
	return item

func measure(label:String,step:float)->Dictionary:
	var old:Image
	var changes:=.0
	var brightness:=.0
	var samples:=0
	for i in 74:
		await process_frame
		cabin.position.y+=step
		await RenderingServer.frame_post_draw
		if i<24:continue
		var image:=root.get_texture().get_image()
		if i==60:check(image.save_png(out+"/"+label+".png")==OK,label+" picture")
		if old!=null:
			for y in range(190,506,4):
				for x in range(267,693,5):
					var level:=image.get_pixel(x,y).get_luminance()
					brightness+=level
					changes+=absf(level-old.get_pixel(x,y).get_luminance())
					samples+=1
		old=image
	var measured:={"level":brightness/samples,"change":changes/samples,"samples":samples}
	print(label," mean and frame difference ",measured)
	return measured

func test():
	out="res://.lab/carried"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	sun.free()
	root.add_child(scene)
	scene.add_child(cabin)
	cabin.add_child(camera)
	camera.set_perspective(67.,.045,380.)
	camera.rotation.x=.581
	camera.current=true
	var world:=WorldEnvironment.new()
	env.background_mode=Environment.BG_COLOR
	env.background_color=Color.BLACK
	env.ambient_light_source=Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source=Environment.REFLECTION_SOURCE_DISABLED
	world.environment=env
	scene.add_child(world)
	var panel:=box(Vector3(0.,-.23,-1.02),Vector3(2.16,2.59,.062),Color("928370"))
	panel.mesh.material.metallic=.68
	panel.mesh.material.roughness=.235
	box(Vector3(0.,1.097,.18),Vector3(2.26,.082,2.591),Color("c7bdad"))
	box(Vector3(0.,-1.567,.18),Vector3(2.26,.092,2.591),Color("767370"))
	box(Vector3(.0,-.248,1.446),Vector3(2.26,2.666,.084),Color("897050"))
	for s in [-1.,1.]:box(Vector3(1.104*s,-.248,.18),Vector3(.068,2.666,2.591),Color("aa9476"))
	var strip:=box(Vector3(.0,1.038,-.784),Vector3(2.04,.03,.097),Color("f8eec6"))
	strip.mesh.material.emission_enabled=true
	strip.mesh.material.emission=Color("ffe8d2")
	strip.mesh.material.emission_energy_multiplier=2.52
	var rear:=box(Vector3(.0,1.034,1.107),Vector3(2.04,.03,.095),Color.WHITE)
	rear.mesh.material=strip.mesh.material
	var lamp:=OmniLight3D.new()
	lamp.position=Vector3(.0,.753,.116)
	lamp.omni_range=2.9
	lamp.light_energy=.52
	lamp.light_specular=0.
	cabin.add_child(lamp)
	root.add_child(view)
	view.environment=env
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.set_quality(true,1.)
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	await frames(12)
	var still:=await measure("still",.0)
	var rising:=await measure("rising",.199)
	var falling:=await measure("falling",-.199)
	check(view.using_radiance and root.size==Vector2i(960,600),"native radiance")
	for leg in [rising,falling]:
		check(absf(leg.level-still.level)<.035 and leg.level>.1,"keep highlight")
		check(leg.change<still.change*1.9+.002,"stable reflected light")
	# Anchoring is optional and does not change scene transforms. Check
	# that neither handoff accumulates drift in the registered positions.
	view.set_motion_frame(cabin)
	var first:=await measure("anchored",.199)
	check(view._origin==cabin.global_position,"follow translation")
	check(first.change<.001 and absf(first.level-still.level)<.015,"local light remains still")
	check(absf(camera.global_position.y-14.726)<.001,"unchanged world camera")
	view.set_motion_frame(null)
	var back:=await measure("released",.0)
	check(view._origin==Vector3.ZERO and absf(back.level-still.level)<.015,"back to world space")
	var temporary:=Node3D.new()
	cabin.add_child(temporary)
	view.set_motion_frame(temporary)
	await frames(4)
	check(view._origin==cabin.global_position,"temporary frame attached")
	temporary.queue_free()
	await frames(5)
	check(view._origin==Vector3.ZERO and view._anchor_id==0,"lost anchor released")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Carried checks ",failures)
	quit(0 if failures.is_empty() else 1)
