// A camera for a board or a world that is played by pointing: put it on the camera.
// Right button: drag to orbit. Wheel: nearer or farther, towards what the pointer is on. Left button: pick.
export default script({
  state: { yaw: 0, pitch: -40, distance: 10, focus: [0, 0, 0] as Vec3, x: 0, y: 0 },
  start() {
    aether.call("game.cursor", { free: true })
  },
  update() {
    const s = this.state
    const p = this.input.pointer
    if (p) {
      if (p.held("right") && !p.pressed("right")) {
        s.yaw -= (p.x - s.x) * 270
        s.pitch = Math.max(-85, Math.min(-5, s.pitch - (p.y - s.y) * 180))
      }
      s.x = p.x
      s.y = p.y
      const wanted = (p.pressed("left") && !p.over_ui) || p.wheel !== 0
      const under = wanted && p.ray ? aether.call("sim.raycast", { ...p.ray, max_distance: 1000 }) : null
      if (p.pressed("left") && !p.over_ui) console.log("picked", under?.entity_path ?? "nothing")
      if (p.wheel !== 0) {
        const distance = Math.max(2, Math.min(60, s.distance * Math.pow(0.85, p.wheel)))
        // What is under the pointer stays under it: the focus goes towards it as the camera does.
        const point = under?.point
        const kept = distance / s.distance
        if (point) s.focus = [0, 1, 2].map(i => point[i]! + (s.focus[i]! - point[i]!) * kept) as Vec3
        s.distance = distance
      }
    }
    const yaw = s.yaw * Math.PI / 180
    const pitch = s.pitch * Math.PI / 180
    // From the focus backwards: a camera looks along its -z.
    const back: Vec3 = [Math.sin(yaw) * Math.cos(pitch), -Math.sin(pitch), Math.cos(yaw) * Math.cos(pitch)]
    this.entity.transform.position = [s.focus[0] + back[0] * s.distance, s.focus[1] + back[1] * s.distance, s.focus[2] + back[2] * s.distance]
    const cy = Math.cos(yaw / 2), sy = Math.sin(yaw / 2), cp = Math.cos(pitch / 2), sp = Math.sin(pitch / 2)
    this.entity.transform.rotation = [cy * sp, sy * cp, -sy * sp, cy * cp]
  },
})
