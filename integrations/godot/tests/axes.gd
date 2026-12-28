extends "res://geometry.gd"
# Long, oblique faces generated around a distant origin. Each part and its
# shadow should remain where the author placed them, even for shared meshes.
const TURN:=.59
const OFFSET:=Vector3(556.,.0,1897.)
const HIGH:=3.91
const N:=7

func fence(angle:float)->ArrayMesh:
	var mesh:=ArrayMesh.new()
	var pose:=Basis(Vector3.UP,angle)
	for i in N:
		var box:=BoxMesh.new()
		box.size=Vector3(3.8,.06,.245)
		var data:=box.get_mesh_arrays()
		var points:PackedVector3Array=data[Mesh.ARRAY_VERTEX]
		var normals:PackedVector3Array=data[Mesh.ARRAY_NORMAL]
		for k in points.size():
			points[k]=OFFSET+pose*(points[k]+Vector3.BACK*(i-3)*.464)
			normals[k]=pose*normals[k]
		data[Mesh.ARRAY_VERTEX]=points
		data[Mesh.ARRAY_NORMAL]=normals
		data[Mesh.ARRAY_TANGENT]=null
		mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES,data)
		mesh.surface_set_material(i,material(Color("1d72e9") if i%2 else Color("ad2d19")))
	return mesh

func test():
	out="res://.lab/axes"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.set_orthogonal(9.,.05,80.)
	camera.look_at_from_position(Vector3(0,10,0),Vector3.ZERO,Vector3.FORWARD)
	camera.current=true
	scene.add_child(sun)
	sun.look_at_from_position(Vector3(0,7,7),Vector3.ZERO)
	sun.shadow_enabled=true
	sun.light_energy=1.8
	var plane:=PlaneMesh.new()
	plane.size=Vector2(23,15)
	plane.material=material(Color("cecdcc"))
	body(plane,Vector3.ZERO,scene)
	var mesh:=fence(TURN)
	var a:=body(mesh,Vector3(-3.,HIGH,1.97)-OFFSET,scene)
	var b:=body(mesh,Vector3(3.,HIGH,1.97)-OFFSET,scene)
	root.add_child(view)
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	var first:=await photo("diagonal")
	var lit:=sample(first,Vector3.ZERO).get_luminance()
	check(view.image_status().get("aligned_parts",0)==2*N,"shared oriented mesh")
	for item in [a,b]:
		_shadows(item,first,lit,TURN)
	a.queue_free()
	b.basis=Basis(Vector3.UP,-.52).scaled(Vector3(.85,1.,1.))
	b.position=Vector3(.577,HIGH,1.934)-b.basis*OFFSET
	var moved:=await photo("scaled")
	check(view.image_status().get("aligned_parts",0)==N,"shared release")
	_shadows(b,moved,lit,TURN)
	check(sample(moved,Vector3(-3.,0.,-1.94)).get_luminance()>lit-.1,"removed shadow")
	b.mesh=fence(0.)
	view.refresh(b)
	var third:=await photo("straight")
	check(view.image_status().get("aligned_parts",-1)==0,"straight axes retained")
	_shadows(b,third,lit,0.)
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Ray axes checks ",failures)
	quit(0 if failures.is_empty() else 1)

func _shadows(item:MeshInstance3D,img:Image,lit:float,angle:float):
	var axes:=item.global_basis*Basis(Vector3.UP,angle)
	for i in N:
		var p:=item.global_transform*OFFSET+axes.z*(i-3)*.464
		var s:=p-Vector3(0.,HIGH,HIGH)
		for x in [-1.22,0.,1.22]:
			var q:Vector3=s+axes.x*x
			check(sample(img,q).get_luminance()<lit-.26,"beam at "+str(q))
			check(sample(img,q+axes.z*.232).get_luminance()>lit-.12,"gap at "+str(q))
