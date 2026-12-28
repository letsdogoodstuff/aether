extends "res://geometry.gd"
# Render the same mutable shape under two independent transforms. Inspect the
# projection on the floor, away from the visible meshes themselves.
const LEFT := -1.72
const RIGHT := 1.72
const NORMAL := GeometryInstance3D.SHADOW_CASTING_SETTING_ON
const OFF := GeometryInstance3D.SHADOW_CASTING_SETTING_OFF

func inspect_floor(label:String,left:int,right:int):
	var image:=await photo(label)
	var floor_light:=sample(image,Vector3(0.,0.,-1.)).get_luminance()
	check(floor_light>.36,label+" lit reference")
	for index in 2:
		var x:float=LEFT if index==0 else RIGHT
		var width:int=left if index==0 else right
		for probe in 2:
			var pos:=Vector3(x+probe*.73,0.,-1.)
			var brightness:=sample(image,pos).get_luminance()
			var where:=label+" at "+str(x)+" sample "+str(probe)
			if width>probe:
				check(brightness<floor_light-.22,where+" missing shadow")
			else:
				check(brightness>floor_light-.11,where+" stale shadow")

func test():
	out="res://.lab/mesh_edits"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(8.,.05,80.)
	camera.look_at_from_position(Vector3(0,10,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current=true
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,7,7),Vector3.ZERO)
	sun.shadow_enabled=true
	sun.light_energy=1.8
	var ground:=PlaneMesh.new()
	ground.size=Vector2(24,15)
	ground.material=material(Color("cecdcc"))
	body(ground,Vector3.ZERO,scene)
	var shape:=BoxMesh.new()
	shape.size=Vector3(.5,.14,.58)
	shape.material=material(Color("815b3d"))
	var left:=body(shape,Vector3(LEFT,2.,1.),scene)
	var right:=body(shape,Vector3(RIGHT,2.,1.),scene)
	for member in [left,right]:member.set_meta("aether_static_group",&"awning")
	root.add_child(view)
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	await inspect_floor("small",1,1)
	right.cast_shadow=OFF
	await inspect_floor("off",1,0)
	right.cast_shadow=NORMAL
	await inspect_floor("on",1,1)
	# A manual refresh of one owner must never pin the previous upload on
	# every other owner. Even independent preparation calls must converge.
	shape.size.x=2.1
	view.refresh(left)
	check(view.prepare_geometry(),"prepare first owner")
	view.refresh(right)
	check(view.prepare_geometry(),"prepare second owner")
	await inspect_floor("grown",2,2)
	check(view._meshes.size()==2,"one shared upload and one plane")
	shape.size.x=1.8
	shape.size.x=.5
	await inspect_floor("shrunk",1,1)
	shape.size.x=2.1
	check(view.prepare_geometry(),"prepare from changed signal only")
	await inspect_floor("signal",2,2)
	# One owner leaves while the resource has further edits pending.
	shape.size.x=.5
	left.queue_free()
	check(view.prepare_geometry(),"release while changing")
	await inspect_floor("remaining",0,1)
	check(view._meshes.size()==2,"retired uploads have no remaining owners")
	view.end()
	for connection in shape.changed.get_connections():
		check(connection.callable.get_object()!=view,"no stale resource callbacks")
	check(view.begin(camera),"second start")
	shape.size.x=2.1
	await inspect_floor("new_view",0,2)
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Mesh edit checks ",failures)
	quit(0 if failures.is_empty() else 1)
