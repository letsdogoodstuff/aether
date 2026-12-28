extends "res://geometry.gd"
# A station roof may consist of several independent drawables. Check their
# real shadows when a member disappears, moves, changes mesh, or reappears.
const TURN:=.63
const H:=2.08

func roof(x:float)->ArrayMesh:
	var mesh:=ArrayMesh.new()
	var pose:=Basis(Vector3.UP,TURN)
	# One unskinned surface per node, three separated beams per surface.
	var vertices:=PackedVector3Array()
	var indices:=PackedInt32Array()
	var normals:=PackedVector3Array()
	for i in 3:
		var box:=BoxMesh.new()
		box.size=Vector3(2.33,.068,.31)
		var arrays:=box.get_mesh_arrays()
		var base:=vertices.size()
		for p:Vector3 in arrays[Mesh.ARRAY_VERTEX]:
			vertices.append(Vector3(x,H,1.)+pose*(p+Vector3.BACK*(i-1)*.487))
		for n:Vector3 in arrays[Mesh.ARRAY_NORMAL]:normals.append(pose*n)
		for j:int in arrays[Mesh.ARRAY_INDEX]:indices.append(base+j)
	var rows:=[]
	rows.resize(Mesh.ARRAY_MAX)
	rows[Mesh.ARRAY_VERTEX]=vertices
	rows[Mesh.ARRAY_INDEX]=indices
	rows[Mesh.ARRAY_NORMAL]=normals
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES,rows)
	mesh.surface_set_material(0,material(Color("8c5325")))
	return mesh

func inspect_shadows(label:String,xs:Array,clear:Array,aligned:int):
	var picture:=await photo(label)
	var lit:=sample(picture,Vector3(-1.50,0.,-1.12)).get_luminance()
	check(lit>.33,"lit plane "+label)
	for x in xs:
		check(sample(picture,Vector3(x,0.,1.-H)).get_luminance()<lit-.22,"shadow "+str(x)+" "+label)
	for x in clear:
		check(sample(picture,Vector3(x,0.,1.-H)).get_luminance()>lit-.1,"no ghost "+str(x)+" "+label)
	# Each node is too small for ray_axes.h on its own. An aligned count
	# therefore establishes that a real cross-node group was uploaded.
	check(view.image_status().get("aligned_parts",-1)==aligned,"shared mesh "+label+" "+str(view.image_status()))

func test():
	out="res://.lab/sets"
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
	var plane:=PlaneMesh.new()
	plane.size=Vector2(24,15)
	plane.material=material(Color("cecdcc"))
	body(plane,Vector3.ZERO,scene)
	var left:=body(roof(-3.),Vector3.ZERO,scene)
	var middle:=body(roof(.0),Vector3.ZERO,scene)
	var right:=body(roof(3.),Vector3.ZERO,scene)
	for piece in [left,middle,right]:piece.set_meta("aether_static_group",&"roof")
	var loose:=body(roof(0.),Vector3(5.24,0,0),scene)
	loose.set_meta("aether_static_group","roof")
	loose.cast_shadow=GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	root.add_child(view)
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	await inspect_shadows("three",[-3.,0.,3.],[5.24],3)
	middle.hide()
	await inspect_shadows("hidden",[-3.,3.],[.0,5.24],2)
	middle.show()
	await inspect_shadows("returned",[-3.,0.,3.],[],3)
	right.position.x=2.1
	await inspect_shadows("moved",[-3.,.0,5.1],[3.],2)
	left.queue_free()
	await inspect_shadows("released",[.0,5.1],[-3.,3.],0)
	var fresh:=body(roof(-3.),Vector3.ZERO,scene)
	fresh.set_meta("aether_static_group","roof")
	await inspect_shadows("added",[-3.,.0,5.1],[3.],2)
	fresh.mesh=roof(-4.61)
	view.refresh(fresh)
	await inspect_shadows("refreshed",[-4.61,.0,5.1],[-3.,3.],2)
	middle.visibility_range_end=1.
	await inspect_shadows("culled",[-4.61,5.1],[.0,-3.,3.],0)
	view.end()
	check(view._static_sets.is_empty() and view._regroup.is_empty(),"clean shutdown")
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Static group checks ",failures)
	quit(0 if failures.is_empty() else 1)
