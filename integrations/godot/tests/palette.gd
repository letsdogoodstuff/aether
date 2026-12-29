extends "res://geometry.gd"
## Compare registered palettes against the original packed path and test the ray shadow.
## The skin binds vertex slot zero to bone ONE. Its visible position is set late by a modifier.

class Reach extends SkeletonModifier3D:
	var offset := -.75

	func _process_modification_with_delta(_delta: float) -> void:
		get_skeleton().set_bone_pose_position(1,Vector3.RIGHT*offset)


func bindings(reverse: bool) -> Skin:
	var skin := Skin.new()
	skin.add_named_bind(&"other" if reverse else &"wrist",Transform3D.IDENTITY)
	skin.add_named_bind(&"wrist" if reverse else &"other",Transform3D.IDENTITY)
	return skin


func packed(rid: RID) -> PackedFloat32Array:
	var data := PackedFloat32Array()
	for i in RenderingServer.skeleton_get_bone_count(rid):
		var t := RenderingServer.skeleton_bone_get_transform(rid,i)
		for v: Vector3 in [t.basis.x,t.basis.y,t.basis.z,t.origin]:
			data.append_array([v.x,v.y,v.z])
	return data


func current(item: MeshInstance3D, expected: float):
	var rid := item.get_skin_reference().get_skeleton()
	check(is_equal_approx(RenderingServer.skeleton_bone_get_transform(rid,0).origin.x,expected),"final bind order and modifier")
	var rows: PackedInt32Array = view._rigs[item.get_instance_id()].slots
	# pose() reports false only when the rows, dimensions and every joint match.
	check(not view._light.pose(rows,packed(rid)),"submitted palette matches this frame")


func registrations(a: RID, b: RID):
	# A separate CPU-only registration table exercises multiple surfaces of the
	# same skinned actor, deletion and recycling without touching the live view.
	var probe: Object = ClassDB.instantiate("AetherLight")
	var first := PackedInt32Array([1,2])
	var second := PackedInt32Array([3])
	var third := PackedInt32Array([4])
	var empty := PackedFloat32Array()
	check(probe.pose_skeleton(first,a,1),"initial direct palette")
	check(probe.pose_skeleton(second,a,1),"shared skin with independent rows")
	check(not probe.pose(second,packed(a)),"shared transform equality")
	check(probe.pose(first,empty),"retire first owner")
	check(probe.pose_skeleton(first,b,1),"recycle row for a different skeleton")
	check(not probe.pose(first,packed(b)),"new joint count and transforms")
	check(probe.pose_skeleton(third,a,1),"re-read after cached owner was recycled")
	check(not probe.pose(third,packed(a)),"no aliases to recycled rows")
	check(probe.pose_skeleton(PackedInt32Array([4,5]),a),"surface list change")
	check(probe.pose_skeleton(second,RID()),"missing skin retires palette")
	check(not probe.pose(second,empty),"idempotent release")


func test():
	out="res://.lab/palette"
	if root.current_screen!=1 or not root.unfocusable or root.has_focus() or not View.available():
		quit(2)
		return
	DirAccess.make_dir_recursive_absolute(out)
	root.add_child(scene)
	scene.add_child(camera)
	camera.keep_aspect=Camera3D.KEEP_HEIGHT
	camera.set_orthogonal(8.6,.05,80.)
	camera.look_at_from_position(Vector3(0,11,10),Vector3.ZERO)
	camera.current=true
	scene.add_child(sun)
	sun.look_at_from_position(-shadow*8,Vector3.ZERO)
	sun.shadow_enabled=true
	sun.light_energy=1.6
	var plane:=PlaneMesh.new()
	plane.size=Vector2(25,25)
	plane.material=material(Color("bebbb4"))
	body(plane,Vector3.ZERO,scene)
	var mesh:=skinned_box()
	var skel:=Skeleton3D.new()
	skel.position=Vector3(-1.6,1.5,-.5)
	skel.add_bone("other")
	skel.add_bone("wrist")
	scene.add_child(skel)
	var item:=body(mesh,Vector3.ZERO,skel)
	item.skeleton=NodePath("..")
	item.skin=bindings(false)
	# A non-rigid, rotated basis catches transposition or accidental normalization.
	skel.set_bone_pose_position(0,Vector3.LEFT*.75)
	skel.set_bone_pose_rotation(0,Quaternion(Vector3.UP,.38))
	skel.set_bone_pose_scale(0,Vector3(1.1,.85,1.2))
	var reach:=Reach.new()
	skel.add_child(reach)
	var neighbor:=rig(mesh,Vector3(2,1.5,-.5),.28)
	var second:=neighbor.get_child(0) as MeshInstance3D
	await frames(4)
	root.add_child(view)
	view.shaders=ProjectSettings.globalize_path("res://addons/aether/shaders")
	view.radiance=false
	if not view.begin(camera):
		print(view.problem)
		quit(2)
		return
	print("Native skin sampling ",view._can_sample_skin)
	if OS.get_environment("AETHER_REQUIRE_NATIVE_PALETTES")=="1":
		check(view._can_sample_skin,"RenderingServer bindings built")
	var left:=skel.position+Vector3.LEFT*.75
	var right:=skel.position+Vector3.RIGHT*.75
	var before:=await photo("before")
	current(item,-.75)
	current(second,.28)
	if view._can_sample_skin:
		registrations(item.get_skin_reference().get_skeleton(),second.get_skin_reference().get_skeleton())
	reach.offset=.75
	skel.set_bone_pose_position(1,Vector3.UP*.1)
	await frames(1)
	current(item,.75)
	var after:=await photo("after")
	check(shade(after,left)-shade(before,left)>.12 and shade(before,right)-shade(after,right)>.12,"late modifier moves the ray shadow")
	view.native_palettes=false
	view.restart()
	var reference:=await photo("reference")
	current(item,.75)
	for point: Vector3 in [left,right]:
		check(absf(shade(after,point)-shade(reference,point))<.04,"native and packed shadows agree")
	view.native_palettes=true
	item.skin=bindings(true)
	view.refresh(item)
	var rebound:=await photo("rebound")
	current(item,-.75)
	check(shade(rebound,right)-shade(after,right)>.12 and shade(after,left)-shade(rebound,left)>.12,"named skin remap moves the shadow")
	var rows: PackedInt32Array = view._rigs[item.get_instance_id()].slots
	item.free()
	check(not view._light.pose(rows,PackedFloat32Array()),"tree exit cleared the submitted rig")
	view.end()
	view.queue_free()
	scene.queue_free()
	await frames(4)
	print("Palette checks ",failures)
	quit(0 if failures.is_empty() else 1)
